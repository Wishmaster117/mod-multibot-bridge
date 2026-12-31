#include "Bag.h"
#include "Chat.h"
#include "CharacterCache.h"
#include "Config.h"
#include "Creature.h"
#include "DatabaseEnv.h"
#include "DBCStores.h"
#include "BudgetValues.h"
#include "ChatHelper.h"
#include "GameObject.h"
#include "Group.h"
#include "GuildMgr.h"
#include "Item.h"
#include "ItemPackets.h"
#include "ItemUsageValue.h"
#include "LockedQueue.h"
#include "LootObjectStack.h"
#include "LootMgr.h"
#include "StatsWeightCalculator.h"
#include "RandomItemMgr.h"
#include <memory>
#include "Log.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "ObjectGuid.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "QuestDef.h"
#include "QuestPackets.h"
#include "CharmInfo.h"
#include "CreatureAI.h"
#include "Pet.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotFactory.h"
#include "PlayerbotMgr.h"
#include "PlayerbotRepository.h"
#include "Playerbots.h"
#include "RandomPlayerbotMgr.h"
#include "ReputationMgr.h"
#include "AttackAction.h"
#include "Engine.h"
#include "AiObjectContext.h"
#include "AiFactory.h"
#include "Event.h"
#include "EventProcessor.h"
#include "Strategy.h"
// TravelAction.h predates GoTravel. The dedicated value header arrived with that API.
#if __has_include("GoTravelValue.h")
#include "TravelAction.h"
#endif
#include "Trigger.h"
#include "Formations.h"
#include "ScriptedGossip.h"
#include "ScriptMgr.h"
#include "SharedDefines.h"
#include "Spell.h"
#include "SpellHistory.h"
#include "SpellMgr.h"
#include "Trainer.h"
#include "Unit.h"
#include "World.h"
#include "WorldPacket.h"
#include "WorldSession.h"

#include <algorithm>
#include <cerrno>
#include <atomic>
#include <random>
#include <unordered_set>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <chrono>
#include <deque>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

// mod-playerbots #2854 renamed PlayerbotAIConfig members; support old and new headers.
// Once all supported Playerbots versions have the new names, this compatibility layer can be removed.
#define PLAYERBOT_CONFIG(newName, oldName)           \
    ([](auto& config) -> auto& {                     \
        if constexpr (requires { config.newName; }) \
            return config.newName;                   \
        else                                         \
            return config.oldName;                   \
    }(sPlayerbotAIConfig))

namespace
{
char const* const kAddonPrefix = "MBOT";
char const* const kAddonEnvelope = "MBOT\t";
char const* const kBridgeName = "mod-multibot-bridge";
char const* const kProtocolVersion = "1";
char const kFieldSeparator = '~';

template <typename Config>
concept PlayerbotConfigRenamed = requires { Config::Instance(); };

// Follow the config-file key prefix of the Playerbots headers used at build time.
char const* const kPlayerbotConfigPrefix =
    PlayerbotConfigRenamed<PlayerbotAIConfig> ? "Playerbots." : "AiPlayerbot.";

std::size_t constexpr kMaxBridgeWireLength = 255;
std::size_t constexpr kMaxBridgePayloadLength = kMaxBridgeWireLength - 5;
std::size_t constexpr kMaxOpcodeLength = 24;
std::size_t constexpr kMaxRequestTypeLength = 32;
std::size_t constexpr kMaxBotNameLength = 64;
std::size_t constexpr kMaxTokenLength = 64;
std::size_t constexpr kMaxEncodedFieldLength = 192;
std::size_t constexpr kMaxCommandLength = 160;
std::size_t constexpr kMaxStateBots = 128;
std::size_t constexpr kMaxStateStrategiesPerScope = 256;
std::size_t constexpr kMaxStrategyOperations = 32;
std::size_t constexpr kMaxStrategyNameLength = 96;
std::size_t constexpr kMaxStrategyMatchedBots = 128;
std::size_t constexpr kStrategyMutationRateLimit = 24;
std::chrono::milliseconds constexpr kStrategyMutationRateWindow(2000);
std::size_t constexpr kItemActionRateLimit = 24;
std::chrono::milliseconds constexpr kItemActionRateWindow(2000);
std::size_t constexpr kInventoryExactRateLimit = 8;
std::chrono::milliseconds constexpr kInventoryExactRateWindow(2000);
std::size_t constexpr kBankSnapshotRateLimit = 4;
std::chrono::milliseconds constexpr kBankSnapshotRateWindow(2000);
std::size_t constexpr kBankSnapshotMaxRequesterStates = 512;
std::size_t constexpr kInventoryItemMoveRateLimit = 8;
std::chrono::milliseconds constexpr kInventoryItemMoveRateWindow(2000);
std::chrono::seconds constexpr kInventoryItemMoveReplayTtl(10);
std::size_t constexpr kInventoryItemMoveMaxRecentTokens = 32;
std::size_t constexpr kInventoryItemMoveMaxRequesterStates = 512;
std::size_t constexpr kInventoryItemTradeRateLimit = 8;
std::chrono::milliseconds constexpr kInventoryItemTradeRateWindow(2000);
std::chrono::seconds constexpr kInventoryItemTradeReplayTtl(10);
std::size_t constexpr kInventoryItemTradeMaxRecentTokens = 32;
std::size_t constexpr kInventoryItemTradeMaxRequesterStates = 512;
std::size_t constexpr kInventoryItemDepositExactRateLimit = 8;
std::chrono::milliseconds constexpr kInventoryItemDepositExactRateWindow(2000);
std::chrono::seconds constexpr kInventoryItemDepositExactReplayTtl(10);
std::size_t constexpr kInventoryItemDepositExactMaxRecentTokens = 32;
std::size_t constexpr kInventoryItemDepositExactMaxRequesterStates = 512;
std::size_t constexpr kLootRuleItemRateLimit = 8;
std::chrono::milliseconds constexpr kLootRuleItemRateWindow(2000);
std::chrono::seconds constexpr kLootRuleItemReplayTtl(10);
std::size_t constexpr kLootRuleItemMaxRecentTokens = 32;
std::size_t constexpr kLootRuleItemMaxRequesterStates = 512;
std::size_t constexpr kLootRuleItemMaxMatchedBots = 128;
std::size_t constexpr kLootRuleItemPersistenceBudget = 128;
std::chrono::seconds constexpr kLootRuleItemPersistenceWindow(10);
std::size_t constexpr kInventoryItemEquipRateLimit = 8;
std::chrono::milliseconds constexpr kInventoryItemEquipRateWindow(2000);
std::chrono::seconds constexpr kInventoryItemEquipReplayTtl(10);
std::size_t constexpr kInventoryItemEquipMaxRecentTokens = 32;
std::size_t constexpr kInventoryItemEquipMaxRequesterStates = 512;
std::size_t constexpr kInventoryItemUnequipRateLimit = 8;
std::chrono::milliseconds constexpr kInventoryItemUnequipRateWindow(2000);
std::chrono::seconds constexpr kInventoryItemUnequipReplayTtl(10);
std::size_t constexpr kInventoryItemUnequipMaxRecentTokens = 32;
std::size_t constexpr kInventoryItemUnequipMaxRequesterStates = 512;
std::size_t constexpr kInventoryItemDestroyRateLimit = 8;
std::chrono::milliseconds constexpr kInventoryItemDestroyRateWindow(2000);
std::chrono::seconds constexpr kInventoryItemDestroyReplayTtl(10);
std::size_t constexpr kInventoryItemDestroyMaxRecentTokens = 32;
std::size_t constexpr kInventoryItemDestroyMaxRequesterStates = 512;
std::size_t constexpr kInventoryItemUseRateLimit = 8;
std::chrono::milliseconds constexpr kInventoryItemUseRateWindow(2000);
std::chrono::seconds constexpr kInventoryItemUseReplayTtl(10);
std::size_t constexpr kInventoryItemUseMaxRecentTokens = 32;
std::size_t constexpr kInventoryItemUseMaxRequesterStates = 512;
std::size_t constexpr kInventoryItemSellRateLimit = 8;
std::chrono::milliseconds constexpr kInventoryItemSellRateWindow(2000);
std::chrono::seconds constexpr kInventoryItemSellReplayTtl(10);
std::size_t constexpr kInventoryItemSellMaxRecentTokens = 32;
std::size_t constexpr kInventoryItemSellMaxRequesterStates = 512;
std::size_t constexpr kVendorBuybackRateLimit = 8;
std::chrono::milliseconds constexpr kVendorBuybackRateWindow(2000);
std::chrono::seconds constexpr kVendorBuybackReplayTtl(10);
std::size_t constexpr kVendorBuybackMaxRecentTokens = 32;
std::size_t constexpr kVendorBuybackMaxRequesterStates = 512;
std::size_t constexpr kTalentApplyRateLimit = 4;
std::chrono::milliseconds constexpr kTalentApplyRateWindow(2000);
std::chrono::seconds constexpr kTalentApplyReplayTtl(10);
std::size_t constexpr kTalentApplyMaxRecentTokens = 32;
std::size_t constexpr kTalentApplyMaxRequesterStates = 512;
std::size_t constexpr kMaxTalentApplyBuildLength = 128;
std::size_t constexpr kTalentSpecApplyRateLimit = 4;
std::chrono::milliseconds constexpr kTalentSpecApplyRateWindow(2000);
std::chrono::seconds constexpr kTalentSpecApplyReplayTtl(10);
std::size_t constexpr kTalentSpecApplyMaxRecentTokens = 32;
std::size_t constexpr kTalentSpecApplyMaxRequesterStates = 512;
std::size_t constexpr kTalentSpecMatchRateLimit = 4;
std::chrono::seconds constexpr kTalentSpecMatchRateWindow(2);
std::size_t constexpr kTalentSpecMatchMaxRequesterStates = 512;
uint32 constexpr kTalentSpecVanillaMaxLevel = 60;
uint32 constexpr kTalentSpecBurningCrusadeMaxLevel = 70;
uint32 constexpr kTalentSpecVanillaMaxRow = 6;
uint32 constexpr kTalentSpecBurningCrusadeMaxRow = 8;
uint32 constexpr kTalentSpecExpansionFinalRowColumn = 1;
std::size_t constexpr kQuestAbandonRateLimit = 4;
std::chrono::milliseconds constexpr kQuestAbandonRateWindow(2000);
std::chrono::seconds constexpr kQuestAbandonReplayTtl(10);
std::size_t constexpr kQuestAbandonMaxRecentTokens = 32;
std::size_t constexpr kQuestAbandonMaxRequesterStates = 512;
std::size_t constexpr kQuestProgressRateLimit = 48;
std::chrono::milliseconds constexpr kQuestProgressRateWindow(2000);
std::size_t constexpr kQuestProgressMaxRequesterStates = 512;
std::size_t constexpr kGroupRollRateLimit = 4;
std::chrono::milliseconds constexpr kGroupRollRateWindow(2000);
std::size_t constexpr kSelfBotRateLimit = 8;
std::chrono::milliseconds constexpr kSelfBotRateWindow(2000);
std::size_t constexpr kSelfBotMaxRequesterStates = 512;
std::size_t constexpr kAltRosterRateLimit = 4;
std::chrono::milliseconds constexpr kAltRosterRateWindow(2000);
std::size_t constexpr kAltRosterMaxRequesterStates = 512;
std::size_t constexpr kMaxAltRosterEntries = 128;
std::size_t constexpr kBotLifecycleQueryRateLimit = 256;
std::size_t constexpr kBotLifecycleMutationRateLimit = 64;
std::chrono::milliseconds constexpr kBotLifecycleRateWindow(2000);
std::chrono::seconds constexpr kBotLifecycleReplayTtl(10);
std::chrono::seconds constexpr kBotLifecycleConnectTimeout(10);
std::chrono::seconds constexpr kBotLifecyclePendingRetention(60);
std::size_t constexpr kBotLifecycleMaxRecentTokens = 320;
std::size_t constexpr kBotLifecycleMaxRequesterStates = 512;
std::size_t constexpr kBotLifecycleMaxPendingConnects = 64;
std::chrono::seconds constexpr kSelfBotHeavyActionRateWindow(10);
std::size_t constexpr kSelfBotHeavyActionMaxRequesterStates = 512;
std::size_t constexpr kBotMaintenanceRateLimit = 4;
std::chrono::seconds constexpr kBotMaintenanceRateWindow(10);
std::chrono::seconds constexpr kBotMaintenanceReplayTtl(30);
std::size_t constexpr kBotMaintenanceMaxRecentTokens = 32;
std::size_t constexpr kBotMaintenanceMaxRequesterStates = 512;
std::size_t constexpr kBotWipeRateLimit = 8;
std::chrono::milliseconds constexpr kBotWipeRateWindow(2000);
std::chrono::seconds constexpr kBotWipeReplayTtl(10);
std::size_t constexpr kBotWipeMaxRecentTokens = 64;
std::size_t constexpr kBotWipeMaxRequesterStates = 512;
std::size_t constexpr kSpellbookCastRateLimit = 8;
std::chrono::milliseconds constexpr kSpellbookCastRateWindow(2000);
std::chrono::seconds constexpr kSpellbookCastReplayTtl(10);
std::size_t constexpr kSpellbookCastMaxRecentTokens = 32;
std::size_t constexpr kSpellbookCastMaxRequesterStates = 512;
std::size_t constexpr kSpellbookIgnoreRateLimit = 8;
std::chrono::milliseconds constexpr kSpellbookIgnoreRateWindow(2000);
std::chrono::seconds constexpr kSpellbookIgnoreReplayTtl(10);
std::size_t constexpr kSpellbookIgnoreMaxRecentTokens = 32;
std::size_t constexpr kSpellbookIgnoreMaxRequesterStates = 512;
uint32 constexpr kSpellbookCastGravityLapseTk = 39432;
uint32 constexpr kSpellbookCastGravityLapseMgt = 44226;
std::size_t constexpr kWarlockStoneSwitchMaxPending = 512;
std::size_t constexpr kWarlockStoneSwitchMaxApplyAttempts = 35;
std::chrono::milliseconds constexpr kWarlockStoneSwitchApplyRetryDelay(100);
std::chrono::milliseconds constexpr kWarlockStoneSwitchCreateTimeout(7000);
std::chrono::milliseconds constexpr kWarlockStoneSwitchApplyTimeout(3500);
std::size_t constexpr kEnchantTradeRateLimit = 4;
std::chrono::milliseconds constexpr kEnchantTradeRateWindow(2000);
std::size_t constexpr kMaxEnchantTradeEntries = 256;
std::size_t constexpr kCraftRecipeRateLimit = 4;
std::chrono::milliseconds constexpr kCraftRecipeRateWindow(2000);
std::chrono::seconds constexpr kCraftRecipeReplayTtl(10);
std::size_t constexpr kCraftRecipeMaxRecentTokens = 32;
std::size_t constexpr kCraftRecipeMaxRequesterStates = 512;
std::size_t constexpr kCraftRecipeTargetRateLimit = 4;
std::chrono::milliseconds constexpr kCraftRecipeTargetRateWindow(2000);
std::chrono::seconds constexpr kCraftRecipeTargetReplayTtl(10);
std::size_t constexpr kCraftRecipeTargetMaxRecentTokens = 32;
std::size_t constexpr kCraftRecipeTargetMaxRequesterStates = 512;
std::size_t constexpr kMaxGroupRollItemLinkLength = 160;
char const* const kStateFramingCapability = "STATE_FRAMING_V1";
char const* const kStrategyMutationCapability = "STRATEGY_MUTATION_V1";
char const* const kOutfitCapability = "OUTFIT_V1";
char const* const kOutfitFramingCapability = "OUTFIT_FRAMING_V1";
std::size_t constexpr kMaxOutfitFrameSets = 128;
std::size_t constexpr kMaxOutfitFramePartsPerSet = 128;
char const* const kInventoryCapability = "INVENTORY_V1";
char const* const kEquipObserveCapability = "EQUIP_OBSERVE_V1";
char const* const kEquipEventsCapability = "EQUIP_EVENTS_V1";
char const* const kInventoryExactCapability = "INVENTORY_EXACT_V1";
char const* const kInventoryItemMoveCapability = "ITEM_MOVE_V1";
char const* const kInventoryItemTradeCapability = "ITEM_TRADE_V2";
char const* const kInventoryItemDepositExactCapability = "ITEM_DEPOSIT_EXACT_V1";
char const* const kInventoryItemEquipCapability = "ITEM_EQUIP_V1";
char const* const kInventoryItemUnequipCapability = "ITEM_UNEQUIP_V1";
char const* const kInventoryItemDestroyCapability = "ITEM_DESTROY_V1";
char const* const kInventoryItemUseCapability = "ITEM_USE_V1";
char const* const kInventoryItemSellCapability = "ITEM_SELL_SINGLE_V2";
char const* const kVendorBuybackCapability = "VENDOR_BUYBACK_V1";
char const* const kInventoryBulkSellCapability = "INVENTORY_BULK_SELL_V2";
char const* const kInventoryOpenCapability = "INVENTORY_OPEN_V1";
char const* const kLootRuleItemCapability = "LOOT_RULE_ITEM_V1";
char const* const kQuestAbandonCapability = "QUEST_ABANDON_V1";
char const* const kQuestAbandonTargetCapability = "QUEST_ABANDON_TARGET_V1";
char const* const kQuestProgressCapability = "QUEST_PROGRESS_V1";
char const* const kQuestProgressPushCapability = "QUEST_PROGRESS_PUSH_V1";
char const* const kTalentApplyCapability = "TALENT_APPLY_V1";
char const* const kTalentSpecApplyCapability = "TALENT_SPEC_APPLY_V1";
char const* const kTalentSpecMatchCapability = "TALENT_SPEC_MATCH_V1";
char const* const kGlyphEquipCapability = "GLYPH_EQUIP_V1";
char const* const kCraftRecipeTargetCapability = "CRAFT_RECIPE_TARGET_V1";
char const* const kGroupRollCapability = "GROUP_ROLL_V1";
char const* const kEnchantTradeCapability = "ENCHANT_TRADE_V1";
char const* const kSelfBotCapability = "SELF_BOT_V1";
char const* const kSelfStrategyCapability = "SELF_STRATEGY_V1";
char const* const kSelfActionCapability = "SELF_ACTION_V1";
char const* const kAltRosterCapability = "ALT_ROSTER_V1";
char const* const kBotLifecycleCapability = "BOT_LIFECYCLE_V1";
char const* const kBotAutoConnectCapability = "BOT_AUTO_CONNECT_V1";
char const* const kBotGroupRemoveCapability = "BOT_GROUP_REMOVE_V1";
char const* const kBotGroupLifecycleCapability = "BOT_GROUP_LIFECYCLE_V1";
char const* const kCreatorAddClassCapability = "CREATOR_ADDCLASS_V1";
char const* const kCreatorInitAutoCapability = "CREATOR_INIT_AUTO_V1";
char const* const kCreatorInitAutoFeedbackCapability = "CREATOR_INIT_AUTO_FEEDBACK_V1";
std::chrono::seconds constexpr kCreatorInitAutoRateWindow(3);
std::size_t constexpr kCreatorInitAutoMaxRequesterStates = 512;
char const* const kBotTargetResolveCapability = "BOT_TARGET_RESOLVE_V1";
char const* const kFollowOrderCapability = "FOLLOW_ORDER_V1";
char const* const kStayOrderCapability = "STAY_ORDER_V1";
char const* const kGrindOrderCapability = "GRIND_ORDER_V1";
char const* const kAttackOrderCapability = "ATTACK_ORDER_V1";
char const* const kHunterPetControlCapability = "HUNTER_PET_CONTROL_V1";
char const* const kHunterPetManageCapability = "HUNTER_PET_MANAGE_V1";
char const* const kHunterPetLifecycleCapability = "HUNTER_PET_LIFECYCLE_V1";
std::unordered_set<std::string> gHunterPetDismissedStrategyRestore;
char const* const kFleeOrderCapability = "FLEE_ORDER_V1";
char const* const kBotResetCapability = "BOT_RESET_V1";
char const* const kGroupActionCapability = "GROUP_ACTION_V1";
char const* const kFormationCapability = "FORMATION_V1";
char const* const kRtscOrderCapability = "RTSC_ORDER_V1";
char const* const kQuestAcceptAllCapability = "QUEST_ACCEPT_ALL_V1";
char const* const kQuestTalkCapability = "QUEST_TALK_V1";
char const* const kQuestGameObjectUseCapability = "QUEST_GAMEOBJECT_USE_V1";
char const* const kQuestRewardCapability = "QUEST_REWARD_V1";
char const* const kQuestRewardPolicyCapability = "QUEST_REWARD_POLICY_V1";
char const* const kAutogearOptionsCapability = "AUTOGEAR_OPTIONS_V1";
char const* const kBotMaintenanceCapability = "BOT_MAINTENANCE_V1";
char const* const kBotWipeCapability = "BOT_WIPE_V1";
char const* const kBotSummonCapability = "BOT_SUMMON_V1";
char const* const kBotReleaseCapability = "BOT_RELEASE_V1";
char const* const kSpellbookCastCapability = "SPELLBOOK_CAST_V1";
char const* const kSpellbookIgnoreCapability = "SPELLBOOK_IGNORE_V1";
char const* const kWarlockStoneStateCapability = "WARLOCK_STONE_STATE_V1";
std::size_t constexpr kGroupOrderRateLimit = 8;
std::chrono::milliseconds constexpr kGroupOrderRateWindow(2000);
std::chrono::seconds constexpr kGroupOrderReplayTtl(10);
std::size_t constexpr kGroupOrderMaxRecentTokens = 32;
std::size_t constexpr kGroupOrderMaxRequesterStates = 512;
std::size_t constexpr kGroupOrderMaxMatchedBots = 40;
std::size_t constexpr kFormationQueryRateLimit = 8;
std::chrono::milliseconds constexpr kFormationQueryRateWindow(2000);
std::size_t constexpr kFormationQueryMaxRequesterStates = 512;
uint32 constexpr kMaxItemActionCount = 1000;
uint32 constexpr kMaxInventoryItemMoveCount = 1000;
uint32 constexpr kMaxInventoryItemTradeCount = 1000;
uint32 constexpr kMaxInventoryItemDepositExactCount = 1000;
uint32 constexpr kMaxInventoryItemEquipCount = 1000;
uint32 constexpr kMaxInventoryItemDestroyCount = 1000;
uint32 constexpr kMaxInventoryItemUseCount = 1000;
uint32 constexpr kMaxInventoryItemSellCount = 1000;
uint32 constexpr kMaxVendorBuybackCount = 1000;
uint32 constexpr kQuestProgressWatchIntervalMs = 500;
std::chrono::seconds constexpr kQuestProgressWatchLifetime{180};
uint64 constexpr kQuestProgressHashSeed = 1469598103934665603ULL;
uint64 constexpr kQuestProgressHashMixConstant = 0x9e3779b97f4a7c15ULL;
uint32 constexpr kQuestProgressHashLeftShift = 6;
uint32 constexpr kQuestProgressHashRightShift = 2;
bool gQuestProgressPushEnabled = false;

enum class BridgePayloadStatus
{
    NotBridge,
    Valid,
    Invalid
};

bool LootAdviceEnabled()
{
    return sConfigMgr->GetOption<bool>("MultiBotBridge.EnableLootAdvice", false);
}

bool BridgeConsoleLogsEnabled()
{
    return sConfigMgr->GetOption<bool>("MultiBotBridge.EnableConsoleLogs", true);
}

bool BridgeFileLogsEnabled()
{
    return sConfigMgr->GetOption<bool>("MultiBotBridge.EnableFileLogs", false);
}

Player* FindBotByName(Player* player, std::string const& botName);
Player* FindLocalVisibleEquipmentBot(Player* requester, std::string const& botName);
PlayerbotAI* GetBotAI(Player* bot);
bool ConsumeSelfBotRequestRateLimit(Player* requester);
bool ConsumeSelfBotHeavyActionRateLimit(Player* requester);
std::vector<Player*> GetBridgeVisibleBots(Player* player);
void SendAddonPacket(Player* player, ChatMsg chatType, std::string const& opcode, std::string const& payload = "");
bool SendStateAddonPacket(Player* player, ChatMsg chatType, std::string const& opcode, std::string const& payload);
bool SendProtocolError(Player* player, ChatMsg chatType, std::string const& opcode, std::string const& requestType, std::string const& token, std::string const& reason);
void SendOutfitPackets(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& requestToken);
bool SendOutfitFramedPackets(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& requestToken);
void SendInventoryExactSnapshot(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& requestToken, bool versionTwo);
void RunInventoryItemMoveCommand(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& requestToken, uint8 srcBag, uint8 srcSlot, uint32 srcItemId, uint32 srcCount, uint8 dstBag, uint8 dstSlot, uint32 dstItemId, uint32 dstCount);
void RunInventoryItemTradeCommand(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& requestToken, uint8 srcBag, uint8 srcSlot, uint32 srcItemId, uint32 srcCount, std::string const& expectedGuid);
void RunInventoryItemDepositExactCommand(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& requestToken, std::string const& actionValue, uint8 srcBag, uint8 srcSlot, uint32 srcItemId, uint32 srcCount);
void RunLootRuleItemCommand(Player* requester, ChatMsg replyType, std::string const& scopeValue, std::string const& encodedTarget, std::string const& requestToken, std::string const& actionValue, uint32 itemId);
void SendTrainerPackets(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& requestToken);
void RunOutfitCommand(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& requestToken, std::string const& encodedSuffix, std::string const& persistToken);
void RunTrainerLearnCommand(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& requestToken, std::string const& trainerEntryValue, std::string const& spellIdValue);
void RunProfessionRecipeCraftCommand(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& requestToken, std::string const& skillIdValue, std::string const& spellIdValue, std::string const& itemIdValue);
void RunProfessionRecipeTargetCommand(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& requestToken, uint32 skillId, uint32 spellId, uint32 targetBag, uint32 targetSlot, uint32 targetItemId);
void SendEnchantTradePackets(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& requestToken);
void RunEnchantTradeCommand(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& requestToken, std::string const& spellIdValue);
void RunInventoryItemActionCommand(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& requestToken, std::string const& actionValue, std::string const& itemIdValue, std::string const& countValue);
void RunTalentApplyCommand(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& requestToken, std::string const& build);
void RunTalentSpecApplyCommand(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& requestToken, uint32 slot, uint32 specIndex);
void RunQuestAbandonCommand(Player* requester, ChatMsg replyType, std::string const& requestToken, uint32 questId);
void RunQuestAbandonTargetCommand(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& requestToken, uint32 questId);
void RunGroupRollCommand(Player* requester, ChatMsg replyType, std::string const& requestToken, std::string const& modeValue, std::string const& encodedItemLink);
void RunFormationCommand(Player* requester, ChatMsg replyType, std::string const& scopeValue, std::string const& encodedTarget, std::string const& requestToken, std::string const& encodedFormation);
void RunFollowOrderCommand(Player* requester, ChatMsg replyType, std::string const& requestToken);
void RunStayOrderCommand(Player* requester, ChatMsg replyType, std::string const& requestToken);
void RunGrindOrderCommand(Player* requester, ChatMsg replyType, std::string const& requestToken);
void RunAttackOrderCommand(Player* requester, ChatMsg replyType, std::string const& requestToken, std::string const& audienceValue);
void RunHunterPetControlCommand(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& requestToken, std::string const& actionValue);
void RunHunterPetManageCommand(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& requestToken, std::string const& actionValue, std::string const& argumentValue);
bool IsBotInRequesterGroup(Player* requester, Player* bot);
bool IsBotMasteredByRequester(Player* requester, Player* bot);
void RunFleeOrderCommand(Player* requester, ChatMsg replyType, std::string const& requestToken, std::string const& audienceValue, std::string const& targetName);
void RunGroupActionCommand(Player* requester, ChatMsg replyType, std::string const& requestToken, std::string const& actionValue);
void RunBotMaintenanceCommand(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& requestToken);
void RunBotWipeCommand(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& requestToken);
void RunBotSummonCommand(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& requestToken);
void RunQuestAcceptAllCommand(Player* requester, ChatMsg replyType, std::string const& requestToken);
void SendFormationPackets(Player* requester, ChatMsg replyType, std::string const& scopeValue, std::string const& encodedTarget, std::string const& requestToken);
void SendBotReputationPackets(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& requestToken);
void SendBotEmblemPackets(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& requestToken);
void SendQuestProgressPackets(Player* requester, ChatMsg replyType, std::string const& botName,
                              std::string const& requestToken, bool watch);
std::array<uint32, 3> BuildTalentTabPoints(Player* bot);
uint32 GetPct(uint32 current, uint32 max);

std::string Trim(std::string const& value)
{
    size_t start = value.find_first_not_of(" \t\r\n");
    if (start == std::string::npos)
        return "";

    size_t end = value.find_last_not_of(" \t\r\n");
    return value.substr(start, end - start + 1);
}

std::string ToUpper(std::string value)
{
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) { return std::toupper(c); });
    return value;
}

std::string ToLower(std::string value)
{
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) { return std::tolower(c); });
    return value;
}

std::size_t GetAddonWireLength(std::string const& opcode, std::string const& payload)
{
    std::size_t length = std::char_traits<char>::length(kAddonEnvelope) + opcode.size();
    if (!payload.empty())
        length += 1 + payload.size();
    return length;
}

bool IsAddonPacketWithinBudget(std::string const& opcode, std::string const& payload)
{
    return GetAddonWireLength(opcode, payload) <= kMaxBridgeWireLength;
}

bool SendCapabilitiesPackets(Player* player, ChatMsg chatType)
{
    char const* const capabilities[] =
    {
        "GATHERING_ALERTS_V1",
        kStateFramingCapability,
        kStrategyMutationCapability,
        kOutfitCapability,
        kOutfitFramingCapability,
        kInventoryCapability,
        kEquipObserveCapability,
        kEquipEventsCapability,
        kInventoryExactCapability,
        "INVENTORY_V2",
        kInventoryItemMoveCapability,
        kInventoryItemTradeCapability,
        kInventoryItemDepositExactCapability,
        kInventoryItemEquipCapability,
        kInventoryItemUnequipCapability,
        kInventoryItemDestroyCapability,
        kInventoryItemUseCapability,
        kInventoryItemSellCapability,
        kVendorBuybackCapability,
        kInventoryBulkSellCapability,
        kInventoryOpenCapability,
        kLootRuleItemCapability,
        kQuestAbandonCapability,
        kQuestProgressCapability,
        gQuestProgressPushEnabled ? kQuestProgressPushCapability : nullptr,
        kQuestAbandonTargetCapability,
        kTalentApplyCapability,
        kTalentSpecApplyCapability,
        kTalentSpecMatchCapability,
        kGlyphEquipCapability,
        kCraftRecipeTargetCapability,
        kGroupRollCapability,
        kEnchantTradeCapability,
        kSelfBotCapability,
        kSelfStrategyCapability,
        kSelfActionCapability,
        kAltRosterCapability,
        LootAdviceEnabled() ? "LM_ADVICE_V1" : nullptr,
        kBotLifecycleCapability,
        kBotAutoConnectCapability,
        kBotGroupRemoveCapability,
        kBotGroupLifecycleCapability,
        kCreatorAddClassCapability,
        kCreatorInitAutoCapability,
        kCreatorInitAutoFeedbackCapability,
        kBotTargetResolveCapability,
kFollowOrderCapability,
kStayOrderCapability,
kGrindOrderCapability,
kAttackOrderCapability,
kHunterPetControlCapability,
kHunterPetManageCapability,
kHunterPetLifecycleCapability,
kFleeOrderCapability,
kBotResetCapability,
kGroupActionCapability,
kFormationCapability,
kRtscOrderCapability,
kQuestAcceptAllCapability,
        kQuestTalkCapability,
        kQuestGameObjectUseCapability,
        kQuestRewardCapability,
        kQuestRewardPolicyCapability,
        kAutogearOptionsCapability,
        kBotMaintenanceCapability,
        kBotWipeCapability,
        kBotSummonCapability,
        kBotReleaseCapability,
        kSpellbookCastCapability,
        kSpellbookIgnoreCapability,
        kWarlockStoneStateCapability
    };

    std::vector<std::string> chunks;
    std::string chunk;

    for (char const* const capability : capabilities)
    {
        if (!capability)
            continue;

        std::string const candidate = chunk.empty() ? std::string(capability) : chunk + "," + capability;
        if (IsAddonPacketWithinBudget("CAPS", candidate))
        {
            chunk = candidate;
            continue;
        }

        if (chunk.empty() || !IsAddonPacketWithinBudget("CAPS", capability))
            return false;

        chunks.push_back(chunk);
        chunk = capability;
    }

    if (!chunk.empty())
        chunks.push_back(chunk);

    SendAddonPacket(player, chatType, "CAPS_BEGIN");
    for (std::string const& capabilityChunk : chunks)
        SendAddonPacket(player, chatType, "CAPS", capabilityChunk);
    SendAddonPacket(player, chatType, "CAPS_END");
    SendAddonPacket(
        player,
        chatType,
        "QUEST_REWARD_POLICY",
        PLAYERBOT_CONFIG(AutoPickReward, autoPickReward) == "yes" ? "AUTO" : "MANUAL");
    return true;
}

std::pair<std::string, std::string> SplitOnce(std::string const& value, char separator)
{
    size_t const pos = value.find(separator);
    if (pos == std::string::npos)
        return {value, ""};

    return {value.substr(0, pos), value.substr(pos + 1)};
}

std::vector<std::string> SplitFields(std::string const& value)
{
    std::vector<std::string> fields;
    std::size_t start = 0;

    while (true)
    {
        std::size_t const pos = value.find(kFieldSeparator, start);
        if (pos == std::string::npos)
        {
            fields.push_back(value.substr(start));
            break;
        }

        fields.push_back(value.substr(start, pos - start));
        start = pos + 1;
    }

    return fields;
}

bool HasControlCharacter(std::string const& value)
{
    for (unsigned char const c : value)
        if (c < 0x20 || c == 0x7F)
            return true;

    return false;
}

bool IsValidProtocolName(std::string const& value, std::size_t maxLength)
{
    if (value.empty() || value.size() > maxLength)
        return false;

    for (unsigned char const c : value)
        if (!std::isalnum(c) && c != '_')
            return false;

    return true;
}

bool IsValidRawField(std::string const& value, std::size_t maxLength, bool allowEmpty)
{
    if (value.size() > maxLength || HasControlCharacter(value))
        return false;

    return allowEmpty || !value.empty();
}

bool IsValidCanonicalRawField(std::string const& value, std::size_t maxLength, bool allowEmpty)
{
    return value == Trim(value) && IsValidRawField(value, maxLength, allowEmpty);
}

bool IsValidRequestToken(std::string const& value)
{
    if (!IsValidCanonicalRawField(value, kMaxTokenLength, false))
        return false;

    for (unsigned char const c : value)
        if (!std::isalnum(c) && c != '-' && c != '_' && c != '.' && c != ':')
            return false;

    return true;
}

int HexDigitValue(unsigned char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';

    c = static_cast<unsigned char>(std::toupper(c));
    if (c >= 'A' && c <= 'F')
        return 10 + c - 'A';

    return -1;
}

bool TryUrlDecodeField(std::string const& value, std::string& out, std::size_t maxDecodedLength, bool allowEmpty)
{
    if (value.size() > kMaxEncodedFieldLength)
        return false;

    out.clear();
    out.reserve(value.size());

    for (std::size_t i = 0; i < value.size(); ++i)
    {
        unsigned char decoded = static_cast<unsigned char>(value[i]);

        if (value[i] == '%')
        {
            if (i + 2 >= value.size())
                return false;

            int const high = HexDigitValue(static_cast<unsigned char>(value[i + 1]));
            int const low = HexDigitValue(static_cast<unsigned char>(value[i + 2]));
            if (high < 0 || low < 0)
                return false;

            decoded = static_cast<unsigned char>((high << 4) | low);
            i += 2;
        }

        if (decoded < 0x20 || decoded == 0x7F)
            return false;

        out.push_back(static_cast<char>(decoded));
        if (out.size() > maxDecodedLength)
            return false;
    }

    return allowEmpty || !out.empty();
}

bool IsValidEncodedField(std::string const& value, std::size_t maxDecodedLength, bool allowEmpty)
{
    std::string decoded;
    return TryUrlDecodeField(value, decoded, maxDecodedLength, allowEmpty);
}

bool TryParseUint32Field(std::string const& value, uint32 minValue, uint32 maxValue, uint32& parsed)
{
    std::string const canonical = Trim(value);
    if (canonical.empty() || canonical != value || canonical.size() > 10)
        return false;

    uint64 result = 0;
    for (unsigned char const c : canonical)
    {
        if (!std::isdigit(c))
            return false;

        result = result * 10 + static_cast<uint64>(c - '0');
        if (result > maxValue)
            return false;
    }

    if (result < minValue)
        return false;

    parsed = static_cast<uint32>(result);
    return true;
}

std::string GetSafeErrorToken(std::vector<std::string> const& fields, std::size_t index)
{
    if (index >= fields.size() || !IsValidRequestToken(fields[index]))
        return "";

    return fields[index];
}

std::string SanitizeLogValue(std::string const& value, std::size_t maxLength)
{
    std::string out;
    out.reserve(std::min(value.size(), maxLength));

    for (unsigned char const c : value)
    {
        if (out.size() >= maxLength)
            break;

        if (c < 0x20 || c == 0x7F)
            out.push_back('?');
        else
            out.push_back(static_cast<char>(c));
    }

    if (value.size() > maxLength)
        out += "...";

    return out;
}

// MB_BRIDGE_FILELOGS_V1_BEGIN
// Log file handles must never resolve through an attacker-replaced symbolic link.
// Native open + no-follow flag + descriptor validation avoid check/open races.
class SecureBridgeLogOutput
{
public:
    ~SecureBridgeLogOutput() { Close(); }
    SecureBridgeLogOutput(SecureBridgeLogOutput const&) = delete;
    SecureBridgeLogOutput& operator=(SecureBridgeLogOutput const&) = delete;
    SecureBridgeLogOutput() = default;

    bool Open(std::filesystem::path const& path, bool truncate)
    {
        Close();
#ifdef _WIN32
        // Open an existing object without following its reparse point, or create
        // a new object atomically. Never use CREATE_ALWAYS before validation.
        HANDLE file = ::CreateFileW(path.c_str(), GENERIC_WRITE | FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (file == INVALID_HANDLE_VALUE && ::GetLastError() == ERROR_FILE_NOT_FOUND)
            file = ::CreateFileW(path.c_str(), GENERIC_WRITE | FILE_READ_ATTRIBUTES,
                FILE_SHARE_READ, nullptr, CREATE_NEW, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (file == INVALID_HANDLE_VALUE)
            return false;
        BY_HANDLE_FILE_INFORMATION information{};
        LARGE_INTEGER size{};
        if (!::GetFileInformationByHandle(file, &information) ||
            (information.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) ||
            !::GetFileSizeEx(file, &size) || size.QuadPart < 0)
        {
            ::CloseHandle(file);
            return false;
        }
        if (truncate)
        {
            LARGE_INTEGER zero{};
            if (!::SetFilePointerEx(file, zero, nullptr, FILE_BEGIN) || !::SetEndOfFile(file))
            {
                ::CloseHandle(file);
                return false;
            }
        }
        _handle = file;
        _size = truncate ? 0 : static_cast<std::uintmax_t>(size.QuadPart);
#else
        int const fd = ::open(path.c_str(), O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0644);
        if (fd < 0)
            return false;
        struct stat information{};
        if (::fstat(fd, &information) != 0 || !S_ISREG(information.st_mode) || information.st_size < 0 ||
            (truncate && ::ftruncate(fd, 0) != 0))
        {
            ::close(fd);
            return false;
        }
        _fd = fd;
        _size = truncate ? 0 : static_cast<std::uintmax_t>(information.st_size);
#endif
        return true;
    }

    std::uintmax_t Size() const { return _size; }

    bool Flush()
    {
#ifdef _WIN32
        return _handle != INVALID_HANDLE_VALUE; // WriteFile already sends data to the OS.
#else
        return _fd >= 0; // write() has no userspace stream buffer to flush.
#endif
    }

    bool Write(std::string const& data)
    {
#ifdef _WIN32
        if (_handle == INVALID_HANDLE_VALUE || data.size() > std::numeric_limits<DWORD>::max())
            return false;
        LARGE_INTEGER zero{};
        DWORD written = 0;
        if (!::SetFilePointerEx(_handle, zero, nullptr, FILE_END) ||
            !::WriteFile(_handle, data.data(), static_cast<DWORD>(data.size()), &written, nullptr) ||
            written != data.size())
            return false;
#else
        if (_fd < 0)
            return false;
        std::size_t done = 0;
        while (done < data.size())
        {
            ssize_t const written = ::write(_fd, data.data() + done, data.size() - done);
            if (written < 0 && errno == EINTR)
                continue;
            if (written <= 0)
                return false;
            done += static_cast<std::size_t>(written);
        }
#endif
        _size += data.size();
        return Flush();
    }

    void Close()
    {
#ifdef _WIN32
        if (_handle != INVALID_HANDLE_VALUE)
        {
            ::CloseHandle(_handle);
            _handle = INVALID_HANDLE_VALUE;
        }
#else
        if (_fd >= 0)
        {
            ::close(_fd);
            _fd = -1;
        }
#endif
        _size = 0;
    }

private:
#ifdef _WIN32
    HANDLE _handle = INVALID_HANDLE_VALUE;
#else
    int _fd = -1;
#endif
    std::uintmax_t _size = 0;
};

// Diagnostic traffic only. All filesystem writes stay inside the configured LogsDir.
// When disabled (the default), no file is opened or created.
void WriteBridgeFileLog(std::string const& message)
{
    if (!BridgeFileLogsEnabled())
        return;

    constexpr std::uintmax_t maxFileBytes = 16u * 1024u * 1024u;
    constexpr int rotatedFiles = 3;
    static std::mutex logMutex;
    static SecureBridgeLogOutput output;
    static std::uintmax_t fileBytes = 0;
    static bool initialized = false;
    static bool disabledAfterError = false;

    std::lock_guard<std::mutex> const guard(logMutex);
    if (disabledAfterError)
        return;

    auto fail = [](char const* reason)
    {
        disabledAfterError = true;
        LOG_WARN("server.loading", "MultiBotBridge file logging disabled: {}", reason);
    };

    std::filesystem::path const logPath = std::filesystem::path(sLog->GetLogsDir()) / "MultiBotBridge.log";
    if (!initialized)
    {
        std::error_code ec;
        std::filesystem::path const logDirectory = logPath.has_parent_path()
            ? logPath.parent_path() : std::filesystem::path(".");
        if (!std::filesystem::is_directory(logDirectory, ec) || ec)
        {
            fail("configured log directory is missing or inaccessible");
            return;
        }

        // Open is race-safe: it rejects a symlink/reparse point on the final
        // file name using the actual opened descriptor/handle.
        if (!output.Open(logPath, false))
        {
            fail("cannot securely open log file");
            return;
        }
        fileBytes = output.Size();
        initialized = true;
    }

    auto const now = std::chrono::system_clock::now();
    std::time_t const rawTime = std::chrono::system_clock::to_time_t(now);
    std::tm utcTime{};
#ifdef _WIN32
    if (gmtime_s(&utcTime, &rawTime) != 0)
#else
    if (gmtime_r(&rawTime, &utcTime) == nullptr)
#endif
    {
        fail("cannot convert log timestamp");
        return;
    }
    auto const millis = std::chrono::duration_cast<std::chrono::milliseconds>(
        now.time_since_epoch()).count() % 1000;
    std::ostringstream lineStream;
    lineStream << std::put_time(&utcTime, "%Y-%m-%dT%H:%M:%S") << '.'
               << std::setw(3) << std::setfill('0') << millis << "Z " << message << '\n';
    std::string const line = lineStream.str();

    if (fileBytes + line.size() > maxFileBytes)
    {
        if (!output.Flush())
        {
            fail("cannot flush log file for rotation");
            return;
        }
        output.Close();
        for (int i = rotatedFiles; i >= 1; --i)
        {
            std::filesystem::path from = logPath;
            if (i > 1)
                from += "." + std::to_string(i - 1);
            std::filesystem::path to = logPath;
            to += "." + std::to_string(i);

            std::error_code ec;
            bool const fromExists = std::filesystem::exists(from, ec);
            if (ec)
            {
                fail("cannot inspect rotated log");
                return;
            }
            if (!fromExists)
                continue;
            if (std::filesystem::is_symlink(std::filesystem::symlink_status(from, ec)) || ec)
            {
                fail("rotated log source is a symlink or cannot be inspected");
                return;
            }
            if (std::filesystem::exists(to, ec))
                std::filesystem::remove(to, ec);
            if (ec)
            {
                fail("cannot remove old rotated log");
                return;
            }
            std::filesystem::rename(from, to, ec);
            if (ec)
            {
                fail("cannot rotate log file");
                return;
            }
        }
        if (!output.Open(logPath, true))
        {
            fail("cannot securely reopen log file after rotation");
            return;
        }
        fileBytes = 0;
    }

    if (!output.Write(line))
    {
        fail("cannot write log file");
        return;
    }
    fileBytes += line.size();
}

void LogBridgePacketToFile(char const* direction, Player* player, std::string const& opcode,
                           std::size_t payloadBytes, std::size_t wireBytes, uint32 type)
{
    if (!BridgeFileLogsEnabled())
        return;

    std::ostringstream line;
    line << direction << " player=" << SanitizeLogValue(player->GetName(), kMaxBotNameLength)
         << " opcode=" << SanitizeLogValue(opcode, kMaxOpcodeLength)
         << " payloadBytes=" << payloadBytes << " wireBytes=" << wireBytes
         << " type=" << type;
    WriteBridgeFileLog(line.str());
}

void LogBridgeRejectionToFile(Player* player, std::string const& reason,
                              std::size_t wireBytes, uint32 type)
{
    if (!BridgeFileLogsEnabled())
        return;

    std::ostringstream line;
    line << "REJECT player=" << SanitizeLogValue(player->GetName(), kMaxBotNameLength)
         << " reason=" << SanitizeLogValue(reason, 32)
         << " wireBytes=" << wireBytes << " type=" << type;
    WriteBridgeFileLog(line.str());
}
// MB_BRIDGE_FILELOGS_V1_END

BridgePayloadStatus TryExtractBridgePayload(uint32 lang, std::string const& msg, std::string& payload, std::string& reason)
{
    payload.clear();
    reason.clear();

    if (lang != LANG_ADDON)
        return BridgePayloadStatus::NotBridge;

    std::size_t const envelopeLength = std::char_traits<char>::length(kAddonEnvelope);
    if (msg.size() < envelopeLength || msg.compare(0, envelopeLength, kAddonEnvelope) != 0)
        return BridgePayloadStatus::NotBridge;

    if (msg.size() > kMaxBridgeWireLength)
    {
        reason = "WIRE_TOO_LONG";
        return BridgePayloadStatus::Invalid;
    }

    payload = msg.substr(envelopeLength);
    if (payload.empty())
    {
        reason = "EMPTY_PACKET";
        return BridgePayloadStatus::Invalid;
    }

    if (payload.size() > kMaxBridgePayloadLength)
    {
        reason = "PAYLOAD_TOO_LONG";
        return BridgePayloadStatus::Invalid;
    }

    if (HasControlCharacter(payload))
    {
        reason = "CONTROL_CHARACTER";
        return BridgePayloadStatus::Invalid;
    }

    return BridgePayloadStatus::Valid;
}

std::string UrlEncodeField(std::string const& value)
{
    std::ostringstream out;
    char const* const hex = "0123456789ABCDEF";

    for (unsigned char c : value)
    {
        if (c == '%' || c == '~' || c == '\r' || c == '\n')
        {
            out << '%';
            out << hex[(c >> 4) & 0x0F];
            out << hex[c & 0x0F];
        }
        else
            out << static_cast<char>(c);
    }

    return out.str();
}

std::string UrlDecodeField(std::string const& value)
{
    std::string decoded;
    if (!TryUrlDecodeField(value, decoded, kMaxEncodedFieldLength, true))
        return "";

    return decoded;
}

struct InventorySummaryData
{
    uint32 gold = 0;
    uint32 silver = 0;
    uint32 copper = 0;
    uint32 bagUsed = 0;
    uint32 bagTotal = 16;
};

struct StatsData
{
    std::string name;
    uint32 level = 0;
    uint32 gold = 0;
    uint32 silver = 0;
    uint32 copper = 0;
    uint32 bagUsed = 0;
    uint32 bagTotal = 0;
    uint32 durabilityPct = 0;
    uint32 xpPct = 0;
    uint32 manaPct = 0;
};

struct SpellbookEntryData
{
    uint32 spellId = 0;
    uint32 schoolMask = 0;
    std::string spellName;
};

struct BotSkillEntryData
{
    uint32 skillId = 0;
    std::string category;
    std::string key;
    std::string name;
    uint32 value = 0;
    uint32 maxValue = 0;
};

struct BotReputationEntryData
{
    uint32 factionId = 0;
    std::string name;
    uint32 rank = 0;
    int32 value = 0;
    int32 maxValue = 0;
};

struct SkillDefinition
{
    uint32 skillId = 0;
    char const* key = "";
    char const* name = "";
    char const* category = "";
};

struct BotDetailData
{
    std::string name;
    std::string race;
    std::string gender;
    std::string className;
    uint32 level = 0;
    std::array<uint32, 3> talentTabs = {0, 0, 0};
    uint32 itemLevelScore = 0;
};

struct ProfessionSkillDefinition
{
    uint32 skillId = 0;
    char const* key = "";
};

std::array<ProfessionSkillDefinition, 14> const kProfessionSkillDefinitions = {{
    { SKILL_ALCHEMY, "alchemy" },
    { SKILL_BLACKSMITHING, "blacksmithing" },
    { SKILL_ENCHANTING, "enchanting" },
    { SKILL_ENGINEERING, "engineering" },
    { SKILL_HERBALISM, "herbalism" },
    { SKILL_INSCRIPTION, "inscription" },
    { SKILL_JEWELCRAFTING, "jewelcrafting" },
    { SKILL_LEATHERWORKING, "leatherworking" },
    { SKILL_MINING, "mining" },
    { SKILL_SKINNING, "skinning" },
    { SKILL_TAILORING, "tailoring" },
    { SKILL_COOKING, "cooking" },
    { SKILL_FIRST_AID, "firstaid" },
    { SKILL_FISHING, "fishing" },
}};

std::array<SkillDefinition, 11> const kPrimaryProfessionSkillDefinitions = {{
    { SKILL_ALCHEMY, "alchemy", "Alchemy", "profession" },
    { SKILL_BLACKSMITHING, "blacksmithing", "Blacksmithing", "profession" },
    { SKILL_ENCHANTING, "enchanting", "Enchanting", "profession" },
    { SKILL_ENGINEERING, "engineering", "Engineering", "profession" },
    { SKILL_HERBALISM, "herbalism", "Herbalism", "profession" },
    { SKILL_INSCRIPTION, "inscription", "Inscription", "profession" },
    { SKILL_JEWELCRAFTING, "jewelcrafting", "Jewelcrafting", "profession" },
    { SKILL_LEATHERWORKING, "leatherworking", "Leatherworking", "profession" },
    { SKILL_MINING, "mining", "Mining", "profession" },
    { SKILL_SKINNING, "skinning", "Skinning", "profession" },
    { SKILL_TAILORING, "tailoring", "Tailoring", "profession" },
}};

std::array<SkillDefinition, 3> const kSecondarySkillDefinitions = {{
    { SKILL_COOKING, "cooking", "Cooking", "secondary" },
    { SKILL_FIRST_AID, "firstaid", "First Aid", "secondary" },
    { SKILL_FISHING, "fishing", "Fishing", "secondary" },
}};

std::array<SkillDefinition, 28> const kClassSkillDefinitions = {{
    { 6, "frost", "Frost", "class" },
    { 8, "fire", "Fire", "class" },
    { 26, "arms", "Arms", "class" },
    { 38, "combat", "Combat", "class" },
    { 39, "subtlety", "Subtlety", "class" },
    { 50, "beastmastery", "Beast Mastery", "class" },
    { 51, "survival", "Survival", "class" },
    { 56, "holy", "Holy", "class" },
    { 78, "shadow", "Shadow Magic", "class" },
    { 134, "feralcombat", "Feral Combat", "class" },
    { 163, "marksmanship", "Marksmanship", "class" },
    { 184, "retribution", "Retribution", "class" },
    { 237, "arcane", "Arcane", "class" },
    { 253, "assassination", "Assassination", "class" },
    { 256, "fury", "Fury", "class" },
    { 257, "protection", "Protection", "class" },
    { 267, "paladinprotection", "Protection", "class" },
    { 354, "demonology", "Demonology", "class" },
    { 355, "affliction", "Affliction", "class" },
    { 373, "enhancement", "Enhancement", "class" },
    { 374, "restoration", "Restoration", "class" },
    { 375, "elemental", "Elemental Combat", "class" },
    { 573, "druidrestoration", "Restoration", "class" },
    { 574, "balance", "Balance", "class" },
    { 593, "destruction", "Destruction", "class" },
    { 613, "discipline", "Discipline", "class" },
    { 770, "blood", "Blood", "class" },
    { 771, "deathknightfrost", "Frost", "class" },
}};

std::array<SkillDefinition, 23> const kWeaponSkillDefinitions = {{
    { 43, "swords", "Swords", "weapon" },
    { 44, "axes", "Axes", "weapon" },
    { 45, "bows", "Bows", "weapon" },
    { 46, "guns", "Guns", "weapon" },
    { 54, "maces", "Maces", "weapon" },
    { 55, "twohandedswords", "Two-Handed Swords", "weapon" },
    { 95, "defense", "Defense", "weapon" },
    { 118, "dualwield", "Dual Wield", "weapon" },
    { 136, "staves", "Staves", "weapon" },
    { 160, "twohandedmaces", "Two-Handed Maces", "weapon" },
    { 162, "unarmed", "Unarmed", "weapon" },
    { 172, "twohandedaxes", "Two-Handed Axes", "weapon" },
    { 173, "daggers", "Daggers", "weapon" },
    { 176, "thrown", "Thrown", "weapon" },
    { 226, "crossbows", "Crossbows", "weapon" },
    { 228, "wands", "Wands", "weapon" },
    { 229, "polearms", "Polearms", "weapon" },
    { 473, "fistweapons", "Fist Weapons", "weapon" },
    { 293, "platemail", "Plate Mail", "armor" },
    { 413, "mail", "Mail", "armor" },
    { 414, "leather", "Leather", "armor" },
    { 415, "cloth", "Cloth", "armor" },
    { 433, "shield", "Shield", "armor" },
}};

struct PvpStatsData
{
    std::string name;
    uint32 arenaPoints = 0;
    uint32 honorPoints = 0;

    struct TeamData
    {
        std::string name;
        uint32 rating = 0;
    };

    std::array<TeamData, 3> teams;
};


struct QuestEntryData
{
    uint32 questId = 0;
    bool completed = false;
};

struct QuestProgressRateState
{
    std::deque<std::chrono::steady_clock::time_point> Requests;
};

std::map<std::string, QuestProgressRateState> sQuestProgressRateStates;
std::map<std::string, QuestProgressRateState> sQuestProgressUnwatchRateStates;

void PruneQuestProgressRateState(
    QuestProgressRateState& state,
    std::chrono::steady_clock::time_point const now)
{
    while (!state.Requests.empty() &&
           now - state.Requests.front() >= kQuestProgressRateWindow)
        state.Requests.pop_front();
}

bool ConsumeQuestProgressRateLimit(Player* requester, bool unwatch)
{
    if (!requester)
        return false;

    std::chrono::steady_clock::time_point const now = std::chrono::steady_clock::now();
    std::string const key = requester->GetName();

    // Only unmatched UNWATCH attempts use the cancellation budget.
    auto& states = unwatch ? sQuestProgressUnwatchRateStates : sQuestProgressRateStates;
    auto stateIt = states.find(key);

    if (stateIt == states.end())
    {
        if (states.size() >= kQuestProgressMaxRequesterStates)
        {
            for (auto it = states.begin();
                 it != states.end();)
            {
                PruneQuestProgressRateState(it->second, now);

                if (it->second.Requests.empty())
                    it = states.erase(it);
                else
                    ++it;
            }
        }

        if (states.size() >= kQuestProgressMaxRequesterStates)
            return false;

        stateIt =
            states.emplace(key, QuestProgressRateState()).first;
    }

    QuestProgressRateState& state = stateIt->second;
    PruneQuestProgressRateState(state, now);

    if (state.Requests.size() >= kQuestProgressRateLimit)
        return false;

    state.Requests.push_back(now);
    return true;
}

struct QuestProgressSubscriber
{
    ObjectGuid RequesterGuid;
    ChatMsg ReplyType = CHAT_MSG_WHISPER;
    uint64 LastFingerprint = 0;
    std::string RequestToken;
    std::chrono::steady_clock::time_point ExpiresAt{};
};

struct QuestProgressWatchState
{
    uint32 ElapsedMs = 0;
    ObjectGuid GroupGuid;
    ObjectGuid BotGuid;
    std::vector<QuestProgressSubscriber> Subscribers;
};

// CMSG_MESSAGECHAT runs on the world thread. Keep polling there too, after map workers finish.
// UNWATCH supplies a name. Index by that name to avoid scanning unrelated groups before rate limiting.
std::map<std::string, QuestProgressWatchState> gQuestProgressWatches;
std::atomic<bool> gHasQuestProgressWatches{false};
LockedQueue<std::pair<ObjectGuid, ObjectGuid>> gQuestProgressRemovals;
uint32 gQuestProgressPushSequence = 0;

using TalentSpecRanks = std::map<uint32, uint32>;

struct TalentSpecEntryData
{
    uint32 index = 0;
    std::string name;
    std::string build;
    bool Evaluated = false;
    bool ExactMatch = false;
};

std::string GetRaceName(uint8 raceId)
{
    switch (raceId)
    {
        case 1:
            return "Human";
        case 2:
            return "Orc";
        case 3:
            return "Dwarf";
        case 4:
            return "Night Elf";
        case 5:
            return "Undead";
        case 6:
            return "Tauren";
        case 7:
            return "Gnome";
        case 8:
            return "Troll";
        case 10:
            return "Blood Elf";
        case 11:
            return "Draenei";
        default:
            break;
    }

    // Races added through ChrRaces on custom servers. English like the names
    // above, or the server's DBC locale if the DBC files carry no English text.
    if (ChrRacesEntry const* raceEntry = sChrRacesStore.LookupEntry(raceId))
    {
        char const* name = raceEntry->name[LOCALE_enUS];
        if (!name || !*name)
            name = raceEntry->name[sWorld->GetDefaultDbcLocale()];

        if (name && *name)
            return name;
    }

    return "Unknown";
}

std::string GetClassName(uint8 classId)
{
    switch (classId)
    {
        case 1:
            return "Warrior";
        case 2:
            return "Paladin";
        case 3:
            return "Hunter";
        case 4:
            return "Rogue";
        case 5:
            return "Priest";
        case 6:
            return "DeathKnight";
        case 7:
            return "Shaman";
        case 8:
            return "Mage";
        case 9:
            return "Warlock";
        case 11:
            return "Druid";
        default:
            return "Unknown";
    }
}

uint32 GetTalentRankPoints(TalentEntry const* talentInfo, uint32 spellId)
{
    if (!talentInfo)
        return 1;

    for (uint8 rank = 0; rank < MAX_TALENT_RANK; ++rank)
    {
        if (talentInfo->RankID[rank] == spellId)
            return rank + 1;
    }

    return 1;
}

std::array<uint32, 3> BuildTalentTabPoints(Player* bot)
{
    std::array<uint32, 3> tabs = {0, 0, 0};
    if (!bot)
        return tabs;

    uint8 const activeSpecMask = bot->GetActiveSpecMask();

    for (PlayerTalentMap::const_iterator it = bot->GetTalentMap().begin(); it != bot->GetTalentMap().end(); ++it)
    {
        PlayerTalent const* const playerTalent = it->second;
        if (!playerTalent)
            continue;

        if (playerTalent->State == PLAYERSPELL_REMOVED)
            continue;

        if (playerTalent->specMask && !(playerTalent->specMask & activeSpecMask))
            continue;

        TalentEntry const* const talentInfo = sTalentStore.LookupEntry(playerTalent->talentID);
        if (!talentInfo)
            continue;

        TalentTabEntry const* const talentTab = sTalentTabStore.LookupEntry(talentInfo->TalentTab);
        if (!talentTab || talentTab->tabpage >= tabs.size())
            continue;

        tabs[talentTab->tabpage] += GetTalentRankPoints(talentInfo, it->first);
    }

    return tabs;
}

uint32 BuildItemLevelScore(Player* bot)
{
    if (!bot)
        return 0;

    uint32 score = 0;
    bool hasMainHand = false;
    bool mainHandIsTwoHanded = false;
    bool hasOffHand = false;
    bool const hasTitanGrip = bot->HasSpell(49152);

    for (uint8 slot = EQUIPMENT_SLOT_START; slot <= EQUIPMENT_SLOT_RANGED; ++slot)
    {
        if (slot == EQUIPMENT_SLOT_BODY)
            continue;

        Item* const item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
        if (!item)
            continue;

        ItemTemplate const* const proto = item->GetTemplate();
        if (!proto)
            continue;

        if (slot == EQUIPMENT_SLOT_MAINHAND)
        {
            hasMainHand = true;
            mainHandIsTwoHanded = proto->InventoryType == INVTYPE_2HWEAPON;
        }
        else if (slot == EQUIPMENT_SLOT_OFFHAND)
            hasOffHand = true;

        score += proto->ItemLevel;
    }

    uint32 const divisor = ((hasMainHand && !mainHandIsTwoHanded) || (hasMainHand && hasTitanGrip) || hasOffHand) ? 17 : 16;
    if (!divisor)
        return 0;

    return score / divisor;
}

BotDetailData BuildBotDetail(Player* bot)
{
    BotDetailData detail;
    if (!bot)
        return detail;

    detail.name = bot->GetName();
    detail.race = GetRaceName(static_cast<uint8>(bot->getRace()));
    detail.gender = static_cast<uint8>(bot->getGender()) == 1 ? "Female" : "Male";
    detail.className = GetClassName(static_cast<uint8>(bot->getClass()));
    detail.level = bot->GetLevel();
    detail.talentTabs = BuildTalentTabPoints(bot);
    detail.itemLevelScore = BuildItemLevelScore(bot);
    return detail;
}

std::string BuildBotDetailPayload(Player* bot)
{
    BotDetailData const detail = BuildBotDetail(bot);
    if (detail.name.empty())
        return "";

    std::ostringstream out;
    out << UrlEncodeField(detail.name) << kFieldSeparator << UrlEncodeField(detail.race) << kFieldSeparator
        << UrlEncodeField(detail.gender) << kFieldSeparator << UrlEncodeField(detail.className) << kFieldSeparator
        << detail.level << kFieldSeparator << detail.talentTabs[0] << kFieldSeparator << detail.talentTabs[1]
        << kFieldSeparator << detail.talentTabs[2] << kFieldSeparator << detail.itemLevelScore;
    return out.str();
}

SkillLineAbilityEntry const* GetSkillLineAbilityForSpell(uint32 spellId)
{
    static bool initialized = false;
    static std::map<uint32, SkillLineAbilityEntry const*> spellSkillLines;

    if (!initialized)
    {
        initialized = true;
        for (uint32 index = 0; index < sSkillLineAbilityStore.GetNumRows(); ++index)
            if (SkillLineAbilityEntry const* const skillLine = sSkillLineAbilityStore.LookupEntry(index))
                if (skillLine->Spell)
                    spellSkillLines[skillLine->Spell] = skillLine;
    }

    auto const it = spellSkillLines.find(spellId);
    return it != spellSkillLines.end() ? it->second : nullptr;
}

bool IsSecondarySkillLine(uint32 skillId)
{
    for (SkillDefinition const& definition : kSecondarySkillDefinitions)
        if (definition.skillId == skillId)
            return true;

    return false;
}

bool IsSpellbookExcludedSkillLine(uint32 skillId)
{
    SkillLineEntry const* const skillLine = sSkillLineStore.LookupEntry(skillId);
    if (skillLine && skillLine->categoryId == SKILL_CATEGORY_PROFESSION)
        return true;

    return IsSecondarySkillLine(skillId);
}

bool IsSpellbookExcludedSpell(uint32 spellId)
{
    SkillLineAbilityEntry const* const skillLine = GetSkillLineAbilityForSpell(spellId);
    return skillLine && IsSpellbookExcludedSkillLine(skillLine->SkillLine);
}

void AddSkillEntry(Player* bot, SkillDefinition const& definition, std::vector<BotSkillEntryData>& entries, std::set<uint32>& seen)
{
    if (!bot || !definition.skillId || !seen.insert(definition.skillId).second)
        return;

    uint32 const value = bot->GetSkillValue(definition.skillId);
    uint32 const maxValue = bot->GetMaxSkillValue(definition.skillId);
    if (!value && !maxValue)
        return;

    BotSkillEntryData entry;
    entry.skillId = definition.skillId;
    entry.category = definition.category;
    entry.key = definition.key;
    entry.name = definition.name;
    entry.value = value;
    entry.maxValue = maxValue;
    entries.push_back(entry);
}

std::vector<BotSkillEntryData> BuildBotSkillEntries(Player* bot)
{
    std::vector<BotSkillEntryData> entries;
    std::set<uint32> seen;
    if (!bot)
        return entries;

    for (SkillDefinition const& definition : kClassSkillDefinitions)
        AddSkillEntry(bot, definition, entries, seen);

    for (SkillDefinition const& definition : kPrimaryProfessionSkillDefinitions)
        AddSkillEntry(bot, definition, entries, seen);

    for (SkillDefinition const& definition : kSecondarySkillDefinitions)
        AddSkillEntry(bot, definition, entries, seen);

    for (SkillDefinition const& definition : kWeaponSkillDefinitions)
        AddSkillEntry(bot, definition, entries, seen);

    return entries;
}

std::string BuildBotSkillEntryPayload(Player* bot, std::string const& token, BotSkillEntryData const& entry)
{
    std::ostringstream out;
    out << UrlEncodeField(bot->GetName())
        << kFieldSeparator << token
        << kFieldSeparator << UrlEncodeField(entry.category)
        << kFieldSeparator << entry.skillId
        << kFieldSeparator << UrlEncodeField(entry.key)
        << kFieldSeparator << UrlEncodeField(entry.name)
        << kFieldSeparator << entry.value
        << kFieldSeparator << entry.maxValue;
    return out.str();
}

int32 GetReputationRankBase(ReputationRank rank)
{
    int32 base = ReputationMgr::Reputation_Cap + 1;
    for (int32 i = MAX_REPUTATION_RANK - 1; i >= static_cast<int32>(rank); --i)
        base -= ReputationMgr::PointsInRank[i];

    return base;
}

BotReputationEntryData BuildBotReputationEntry(Player* bot, FactionEntry const* entry)
{
    BotReputationEntryData data;
    if (!bot || !entry)
        return data;

    ReputationMgr& reputationMgr = bot->GetReputationMgr();
    ReputationRank const rank = reputationMgr.GetRank(entry);
    int32 const reputation = reputationMgr.GetReputation(entry->ID);
    int32 const maxValue = ReputationMgr::PointsInRank[rank];
    int32 value = reputation - GetReputationRankBase(rank);

    if (value < 0)
        value = 0;
    if (value > maxValue)
        value = maxValue;

    data.factionId = entry->ID;
    data.name = entry->name[0];
    data.rank = static_cast<uint32>(rank);
    data.value = value;
    data.maxValue = maxValue;
    return data;
}

std::vector<BotReputationEntryData> BuildBotReputationEntries(Player* bot)
{
    std::vector<BotReputationEntryData> entries;
    if (!bot)
        return entries;

    ReputationMgr& reputationMgr = bot->GetReputationMgr();
    FactionStateList const& stateList = reputationMgr.GetStateList();
    entries.reserve(stateList.size());

    for (auto const& itr : stateList)
    {
        FactionState const& faction = itr.second;
        if (!(faction.Flags & FACTION_FLAG_VISIBLE))
            continue;

        if (faction.Flags & (FACTION_FLAG_HIDDEN | FACTION_FLAG_INVISIBLE_FORCED) &&
            !(faction.Flags & FACTION_FLAG_SPECIAL))
            continue;

        FactionEntry const* const entry = sFactionStore.LookupEntry(faction.ID);
        if (!entry)
            continue;

        entries.push_back(BuildBotReputationEntry(bot, entry));
    }

    std::sort(entries.begin(), entries.end(), [](BotReputationEntryData const& left, BotReputationEntryData const& right)
    {
        return left.name < right.name;
    });

    return entries;
}

std::string BuildBotReputationEntryPayload(Player* bot, std::string const& token, BotReputationEntryData const& entry)
{
    std::ostringstream out;
    out << UrlEncodeField(bot->GetName())
        << kFieldSeparator << token
        << kFieldSeparator << entry.factionId
        << kFieldSeparator << UrlEncodeField(entry.name)
        << kFieldSeparator << entry.rank
        << kFieldSeparator << entry.value
        << kFieldSeparator << entry.maxValue;
    return out.str();
}

std::string BuildBotProfessionPayload(Player* bot)
{
    if (!bot)
        return "";

    std::ostringstream out;
    out << UrlEncodeField(bot->GetName()) << kFieldSeparator;

    bool first = true;
    for (ProfessionSkillDefinition const& profession : kProfessionSkillDefinitions)
    {
        uint32 const value = bot->GetSkillValue(profession.skillId);
        uint32 const maxValue = bot->GetMaxSkillValue(profession.skillId);
        if (!value && !maxValue)
            continue;

        if (!first)
            out << ';';
        first = false;

        std::ostringstream token;
        token << profession.key << ':' << value << '/' << maxValue;
        out << UrlEncodeField(token.str());
    }

    return first ? "" : out.str();
}

uint8 ArenaTeamTypeToPayloadIndex(uint8 type)
{
    switch (type)
    {
        case 2:
            return 0;
        case 3:
            return 1;
        case 5:
            return 2;
        default:
            return 3;
    }
}

PvpStatsData BuildPvpStatsData(Player* bot)
{
    PvpStatsData data;
    if (!bot)
        return data;

    data.name = bot->GetName();
    data.arenaPoints = bot->GetArenaPoints();
    data.honorPoints = bot->GetHonorPoints();

    QueryResult result = CharacterDatabase.Query(
        "SELECT at.type, at.name, at.rating "
        "FROM arena_team_member atm "
        "INNER JOIN arena_team at ON at.arenaTeamId = atm.arenaTeamId "
        "WHERE atm.guid = {}",
        bot->GetGUID().GetCounter());

    if (!result)
        return data;

    do
    {
        Field* const fields = result->Fetch();
        uint8 const type = fields[0].Get<uint8>();
        uint8 const index = ArenaTeamTypeToPayloadIndex(type);
        if (index >= data.teams.size())
            continue;

        data.teams[index].name = fields[1].Get<std::string>();
        data.teams[index].rating = fields[2].Get<uint32>();
    }
    while (result->NextRow());

    return data;
}

std::string BuildPvpStatsPayload(Player* bot)
{
    PvpStatsData const data = BuildPvpStatsData(bot);
    if (data.name.empty())
        return "";

    std::ostringstream out;
    out << UrlEncodeField(data.name)
        << kFieldSeparator << data.arenaPoints
        << kFieldSeparator << data.honorPoints;

    for (PvpStatsData::TeamData const& team : data.teams)
    {
        out << kFieldSeparator << UrlEncodeField(team.name)
            << kFieldSeparator << team.rating;
    }

    return out.str();
}

uint32 CountTalentLinkTreePoints(std::string const& tree)
{
    uint32 points = 0;
    for (char const c : tree)
    {
        if (c >= '0' && c <= '9')
            points += static_cast<uint32>(c - '0');
    }

    return points;
}

std::string BuildTalentLinkPointSummary(std::string const& link)
{
    std::array<std::string, 3> trees = {"", "", ""};
    uint8 treeIndex = 0;

    for (char const c : link)
    {
        if (c == '-')
        {
            if (treeIndex < 2)
                ++treeIndex;
            continue;
        }

        if (treeIndex < trees.size())
            trees[treeIndex].push_back(c);
    }

    std::ostringstream out;
    out << CountTalentLinkTreePoints(trees[0]) << '-' << CountTalentLinkTreePoints(trees[1])
        << '-' << CountTalentLinkTreePoints(trees[2]);
    return out.str();
}

std::string GetPremadeSpecConfigString(std::string const& key)
{
    return Trim(sConfigMgr->GetOption<std::string>(key, ""));
}

std::string GetPremadeSpecLink(uint8 classId, uint32 specIndex, uint32 botLevel)
{
    std::vector<uint32> levels;
    levels.push_back(botLevel);
    levels.push_back(80);
    levels.push_back(70);
    levels.push_back(60);
    levels.push_back(40);
    levels.push_back(20);

    std::set<uint32> seen;
    for (uint32 const level : levels)
    {
        if (!level || seen.find(level) != seen.end())
            continue;

        seen.insert(level);

        std::ostringstream key;
        key << kPlayerbotConfigPrefix << "PremadeSpecLink." << static_cast<uint32>(classId) << '.' << specIndex << '.' << level;

        std::string const link = GetPremadeSpecConfigString(key.str());
        if (!link.empty())
            return link;
    }

    return "";
}

// MB_TALENT_SPEC_LEVEL_ADJUSTED_VERIFY_V1_BEGIN
void SimulateTalentSpecLearn(
    Player* bot,
    TalentEntry const* talent,
    uint32 talentRank,
    uint32& freePoints,
    std::map<uint32, uint32>& currentRanks,
    std::map<uint32, uint32>& pointsByTalentTab,
    std::array<uint32, 3>& expectedTabs)
{
    if (!bot || !talent || !freePoints || talentRank >= MAX_TALENT_RANK)
        return;

    TalentTabEntry const* const tabInfo = sTalentTabStore.LookupEntry(talent->TalentTab);
    if (!tabInfo || tabInfo->tabpage >= expectedTabs.size() ||
        !(tabInfo->ClassMask & bot->getClassMask()))
    {
        return;
    }

    uint32 const currentRank = currentRanks[talent->TalentID];
    uint32 const targetRank = talentRank + 1;
    if (currentRank >= targetRank)
        return;

    uint32 const pointCost = targetRank - currentRank;
    if (freePoints < pointCost)
        return;

    if (talent->DependsOn > 0)
    {
        if (TalentEntry const* const dependency = sTalentStore.LookupEntry(talent->DependsOn))
        {
            uint32 const dependencyRank = currentRanks[dependency->TalentID];
            if (dependencyRank <= talent->DependsOnRank)
                return;
        }
    }

    if (talent->Row > 0 &&
        pointsByTalentTab[talent->TalentTab] < talent->Row * MAX_TALENT_RANK)
    {
        return;
    }

    uint32 const spellId = talent->RankID[talentRank];
    if (!spellId || !sSpellMgr->GetSpellInfo(spellId))
        return;

    currentRanks[talent->TalentID] = targetRank;
    pointsByTalentTab[talent->TalentTab] += pointCost;
    expectedTabs[tabInfo->tabpage] += pointCost;
    freePoints -= pointCost;
}

bool BuildLevelAdjustedTalentSpecTabs(
    Player* bot,
    uint32 specIndex,
    std::array<uint32, 3>& expectedTabs,
    TalentSpecRanks* expectedRanks = nullptr)
{
    expectedTabs = {0, 0, 0};
    if (expectedRanks)
        expectedRanks->clear();

    if (!bot || specIndex >= MAX_SPECNO)
        return false;

    uint32 const classId = bot->getClass();
    if (classId >= MAX_CLASSES)
        return false;

    uint32 freePoints = bot->CalculateTalentsPoints();
    if (!freePoints)
        return false;

    std::map<uint32, TalentEntry const*> talentsByPosition;
    uint32 const classMask = bot->getClassMask();
    for (uint32 index = 0; index < sTalentStore.GetNumRows(); ++index)
    {
        TalentEntry const* const talent = sTalentStore.LookupEntry(index);
        if (!talent)
            continue;

        TalentTabEntry const* const tabInfo = sTalentTabStore.LookupEntry(talent->TalentTab);
        if (!tabInfo || tabInfo->tabpage >= expectedTabs.size() ||
            !(tabInfo->ClassMask & classMask))
        {
            continue;
        }

        uint32 const positionKey =
            (static_cast<uint32>(tabInfo->tabpage) << 16) |
            (static_cast<uint32>(talent->Row) << 8) |
            static_cast<uint32>(talent->Col);
        talentsByPosition[positionKey] = talent;
    }

    std::map<uint32, uint32> currentRanks;
    std::map<uint32, uint32> pointsByTalentTab;

    int startLevel = static_cast<int>(bot->GetLevel());
    while (startLevel > 1 && startLevel < 80 &&
           PLAYERBOT_CONFIG(ParsedSpecLinkOrder, parsedSpecLinkOrder)[classId][specIndex][startLevel].empty())
    {
        --startLevel;
    }

    bool sawTemplate = false;
    for (int level = startLevel; level <= 80 && freePoints; ++level)
    {
        std::vector<std::vector<uint32>> const& order =
            PLAYERBOT_CONFIG(ParsedSpecLinkOrder, parsedSpecLinkOrder)[classId][specIndex][level];
        if (order.empty())
            continue;

        sawTemplate = true;
        for (std::vector<uint32> const& parsedTalent : order)
        {
            if (parsedTalent.size() != 4 ||
                parsedTalent[0] >= expectedTabs.size() ||
                !parsedTalent[3])
            {
                return false;
            }

            // Mirror PlayerbotFactory::IsAboveTalentExpansionLimit (private).
            // Do not call LearnTalent or script hooks while reading a catalogue.
            if (PLAYERBOT_CONFIG(LimitTalentsExpansion, limitTalentsExpansion) &&
                ((bot->GetLevel() <= kTalentSpecVanillaMaxLevel &&
                  (parsedTalent[1] > kTalentSpecVanillaMaxRow ||
                   (parsedTalent[1] == kTalentSpecVanillaMaxRow && parsedTalent[2] != kTalentSpecExpansionFinalRowColumn))) ||
                 (bot->GetLevel() <= kTalentSpecBurningCrusadeMaxLevel &&
                  (parsedTalent[1] > kTalentSpecBurningCrusadeMaxRow ||
                   (parsedTalent[1] == kTalentSpecBurningCrusadeMaxRow && parsedTalent[2] != kTalentSpecExpansionFinalRowColumn)))))
            {
                continue;
            }

            uint32 const positionKey =
                (parsedTalent[0] << 16) |
                (parsedTalent[1] << 8) |
                parsedTalent[2];

            auto const talentIt = talentsByPosition.find(positionKey);
            if (talentIt == talentsByPosition.end())
                return false;

            TalentEntry const* const talent = talentIt->second;

            if (talent->DependsOn && freePoints)
            {
                if (TalentEntry const* const dependency =
                        sTalentStore.LookupEntry(talent->DependsOn))
                {
                    uint32 const dependencyRank =
                        std::min<uint32>(talent->DependsOnRank, freePoints - 1);
                    SimulateTalentSpecLearn(
                        bot,
                        dependency,
                        dependencyRank,
                        freePoints,
                        currentRanks,
                        pointsByTalentTab,
                        expectedTabs);
                }
            }

            if (!freePoints)
                break;

            uint32 const talentRank =
                std::min<uint32>(parsedTalent[3], freePoints) - 1;
            SimulateTalentSpecLearn(
                bot,
                talent,
                talentRank,
                freePoints,
                currentRanks,
                pointsByTalentTab,
                expectedTabs);

            if (!freePoints)
                break;
        }
    }

    bool const valid = sawTemplate &&
        (expectedTabs[0] + expectedTabs[1] + expectedTabs[2]) > 0;
    if (valid && expectedRanks)
        for (auto const& rank : currentRanks)
            if (rank.second)
                expectedRanks->emplace(rank.first, rank.second);
    return valid;
}

std::string FormatTalentSpecPointSummary(std::array<uint32, 3> const& tabs)
{
    std::ostringstream summary;
    summary << tabs[0] << '-' << tabs[1] << '-' << tabs[2];
    return summary.str();
}
// MB_TALENT_SPEC_LEVEL_ADJUSTED_VERIFY_V1_END

std::vector<TalentSpecEntryData> BuildTalentSpecEntries(Player* bot, TalentSpecRanks const* actualRanks = nullptr)
{
    std::vector<TalentSpecEntryData> entries;
    if (!bot)
        return entries;

    uint8 const classId = static_cast<uint8>(bot->getClass());

    for (uint32 specIndex = 0; specIndex <= 30; ++specIndex)
    {
        std::ostringstream nameKey;
        nameKey << kPlayerbotConfigPrefix << "PremadeSpecName." << static_cast<uint32>(classId) << '.' << specIndex;

        std::string const specName = GetPremadeSpecConfigString(nameKey.str());
        if (specName.empty())
            continue;

        TalentSpecEntryData entry;
        entry.index = specIndex;
        entry.name = specName;

        std::string const link = GetPremadeSpecLink(classId, specIndex, bot->GetLevel());
        std::array<uint32, 3> levelAdjustedTabs = {0, 0, 0};
        TalentSpecRanks expectedRanks;
        if (!link.empty() &&
            !BuildTalentLinkPointSummary(link).empty() &&
            BuildLevelAdjustedTalentSpecTabs(bot, specIndex, levelAdjustedTabs, actualRanks ? &expectedRanks : nullptr))
        {
            entry.build = FormatTalentSpecPointSummary(levelAdjustedTabs);
            entry.Evaluated = actualRanks != nullptr;
            entry.ExactMatch = actualRanks && *actualRanks == expectedRanks;
        }

        entries.push_back(entry);
    }

    return entries;
}

void SendTalentSpecListPackets(Player* requester, ChatMsg replyType, std::string const& botNameValue, std::string const& tokenValue)
{
    std::string const requestedBotName = Trim(botNameValue);
    std::string const token = Trim(tokenValue);
    Player* const bot = FindBotByName(requester, requestedBotName);

    std::string const effectiveBotName = bot ? bot->GetName() : requestedBotName;
    std::string const headerPayload = UrlEncodeField(effectiveBotName) + std::string(1, kFieldSeparator) + token;

    SendAddonPacket(requester, replyType, "TALENT_SPEC_BEGIN", headerPayload);

    if (bot)
    {
        std::array<uint32, 3> const currentTabs = BuildTalentTabPoints(bot);
        std::ostringstream currentPayload;
        currentPayload << UrlEncodeField(bot->GetName())
            << kFieldSeparator << token
            << kFieldSeparator << (static_cast<uint32>(bot->GetActiveSpec()) + 1)
            << kFieldSeparator << currentTabs[0]
            << kFieldSeparator << currentTabs[1]
            << kFieldSeparator << currentTabs[2];
        SendAddonPacket(requester, replyType, "TALENT_SPEC_CURRENT", currentPayload.str());

        std::vector<TalentSpecEntryData> const specs = BuildTalentSpecEntries(bot);
        for (TalentSpecEntryData const& spec : specs)
        {
            std::ostringstream payload;
            payload << UrlEncodeField(bot->GetName())
                << kFieldSeparator << token
                << kFieldSeparator << spec.index
                << kFieldSeparator << UrlEncodeField(spec.name)
                << kFieldSeparator << spec.build;

            SendAddonPacket(requester, replyType, "TALENT_SPEC_ITEM", payload.str());
        }
    }

    SendAddonPacket(requester, replyType, "TALENT_SPEC_END", headerPayload);
}

// MB_TALENT_SPEC_MATCH_V1_BEGIN
// World-thread catalogue request; do not retain Player pointers or poll bots.
bool ConsumeTalentSpecMatchRateLimit(Player* requester)
{
    if (!requester)
        return false;
    using Clock = std::chrono::steady_clock;
    static std::mutex requestsMutex;
    static std::map<uint32, std::deque<Clock::time_point>> requestsByPlayer;
    std::lock_guard<std::mutex> const lock(requestsMutex);
    auto const now = Clock::now();
    uint32 const key = requester->GetGUID().GetCounter();
    auto prune = [now](std::deque<Clock::time_point>& requests)
    {
        while (!requests.empty() && now - requests.front() >= kTalentSpecMatchRateWindow)
            requests.pop_front();
    };
    auto it = requestsByPlayer.find(key);
    if (it == requestsByPlayer.end())
    {
        if (requestsByPlayer.size() >= kTalentSpecMatchMaxRequesterStates)
        {
            for (auto old = requestsByPlayer.begin(); old != requestsByPlayer.end();)
            {
                prune(old->second);
                if (old->second.empty())
                    old = requestsByPlayer.erase(old);
                else
                    ++old;
            }
        }
        if (requestsByPlayer.size() >= kTalentSpecMatchMaxRequesterStates)
            return false;
        it = requestsByPlayer.emplace(key, std::deque<Clock::time_point>{}).first;
    }
    prune(it->second);
    if (it->second.size() >= kTalentSpecMatchRateLimit)
        return false;
    it->second.push_back(now);
    return true;
}

bool ReadActiveTalentSpecRanks(Player* bot, TalentSpecRanks& ranks)
{
    ranks.clear();
    if (!bot || bot->GetActiveSpec() >= bot->GetSpecsCount() || bot->GetActiveSpec() > 1)
        return false;
    uint8 const mask = bot->GetActiveSpecMask();
    for (auto const& entry : bot->GetTalentMap())
    {
        PlayerTalent const* const talent = entry.second;
        if (!talent)
            return false;
        if (talent->State == PLAYERSPELL_REMOVED || !(talent->specMask & mask))
            continue;

        TalentSpellPos const* const position = GetTalentSpellPos(entry.first);
        if (!position || position->talent_id != talent->talentID || position->rank >= MAX_TALENT_RANK)
            return false;
        TalentEntry const* const info = sTalentStore.LookupEntry(talent->talentID);
        TalentTabEntry const* const tab = info ? sTalentTabStore.LookupEntry(info->TalentTab) : nullptr;
        if (!tab || tab->tabpage >= 3 || !(tab->ClassMask & bot->getClassMask()) ||
            info->RankID[position->rank] != entry.first)
        {
            return false;
        }
        // Exactly one active rank per talent. Reject inconsistent snapshots.
        if (!ranks.emplace(talent->talentID, static_cast<uint32>(position->rank) + 1).second)
            return false;
    }
    return true;
}

void SendTalentSpecMatchPackets(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& token)
{
    Player* const bot = FindLocalVisibleEquipmentBot(requester, botName);
    if (!requester || !requester->GetSession() || !bot || !bot->GetSession() || !bot->IsInWorld() ||
        bot->GetMap() != requester->GetMap() || bot->IsBeingTeleported() || requester->IsBeingTeleported())
    {
        SendProtocolError(requester, replyType, "GET", "TALENT_SPEC_LIST_V2", token, "BOT_UNAVAILABLE");
        return;
    }
    PlayerbotAI* const ai = GetBotAI(bot);
    if (!ai || !ai->GetSecurity() || !ai->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
    {
        SendProtocolError(requester, replyType, "GET", "TALENT_SPEC_LIST_V2", token, "FORBIDDEN");
        return;
    }
    uint32 const slot = static_cast<uint32>(bot->GetActiveSpec()) + 1;
    if (slot < 1 || slot > 2 || slot > bot->GetSpecsCount())
    {
        SendProtocolError(requester, replyType, "GET", "TALENT_SPEC_LIST_V2", token, "BAD_SLOT");
        return;
    }

    TalentSpecRanks actualRanks;
    bool const readable = ReadActiveTalentSpecRanks(bot, actualRanks);
    auto const specs = BuildTalentSpecEntries(bot, readable ? &actualRanks : nullptr);
    auto const points = BuildTalentTabPoints(bot);
    std::string const header = UrlEncodeField(bot->GetName()) + std::string(1, kFieldSeparator) + token;
    std::vector<std::pair<std::string, std::string>> packets;
    packets.emplace_back("TALENT_SPEC_BEGIN", header);
    std::ostringstream current;
    current << header << kFieldSeparator << slot << kFieldSeparator << points[0]
        << kFieldSeparator << points[1] << kFieldSeparator << points[2];
    packets.emplace_back("TALENT_SPEC_CURRENT", current.str());
    uint32 catalogueMask = 0, evaluatedMask = 0, matchMask = 0;
    for (auto const& spec : specs)
    {
        if (spec.index > 30)
            continue;
        uint32 const bit = uint32(1) << spec.index;
        catalogueMask |= bit;
        if (spec.Evaluated)
            evaluatedMask |= bit;
        if (spec.ExactMatch)
            matchMask |= bit;
        std::ostringstream item;
        item << header << kFieldSeparator << spec.index << kFieldSeparator << UrlEncodeField(spec.name)
            << kFieldSeparator << spec.build;
        packets.emplace_back("TALENT_SPEC_ITEM", item.str());
    }
    std::ostringstream match;
    match << header << kFieldSeparator << slot << kFieldSeparator << catalogueMask
        << kFieldSeparator << evaluatedMask << kFieldSeparator << matchMask;
    packets.emplace_back("TALENT_SPEC_MATCH", match.str());
    packets.emplace_back("TALENT_SPEC_END", header);
    for (auto const& packet : packets)
        if (!IsAddonPacketWithinBudget(packet.first, packet.second))
        {
            SendProtocolError(requester, replyType, "GET", "TALENT_SPEC_LIST_V2", token, "SNAPSHOT_TOO_LONG");
            return;
        }
    for (auto const& packet : packets)
        if (!SendStateAddonPacket(requester, replyType, packet.first, packet.second))
            return;
}
// MB_TALENT_SPEC_MATCH_V1_END

uint32 FindGlyphItemId(uint32 glyphId, uint32 spellId)
{
    if (!glyphId && !spellId)
        return 0;

    static std::map<uint32, uint32> glyphItemCache;
    uint32 const cacheKey = glyphId ? glyphId : spellId;
    std::map<uint32, uint32>::const_iterator const cached = glyphItemCache.find(cacheKey);
    if (cached != glyphItemCache.end())
        return cached->second;

    uint32 itemId = 0;
    if (spellId)
    {
        QueryResult direct = WorldDatabase.Query(
            "SELECT entry FROM item_template "
            "WHERE class = 16 AND (spellid_1 = {} OR spellid_2 = {} OR spellid_3 = {} OR spellid_4 = {} OR spellid_5 = {}) "
            "LIMIT 1",
            spellId, spellId, spellId, spellId, spellId);

        if (direct)
            itemId = direct->Fetch()[0].Get<uint32>();
    }

    if (!itemId && glyphId)
    {
        QueryResult result = WorldDatabase.Query(
            "SELECT entry, spellid_1, spellid_2, spellid_3, spellid_4, spellid_5 "
            "FROM item_template WHERE class = 16");

        if (result)
        {
            do
            {
                Field* fields = result->Fetch();

                for (uint8 i = 0; i < 5; ++i)
                {
                    uint32 const itemSpellId = fields[i + 1].Get<uint32>();
                    if (!itemSpellId)
                        continue;

                    SpellInfo const* const itemSpellInfo = sSpellMgr->GetSpellInfo(itemSpellId);
                    if (!itemSpellInfo)
                        continue;

                    for (uint8 effectIndex = 0; effectIndex < MAX_SPELL_EFFECTS; ++effectIndex)
                    {
                        if (itemSpellInfo->Effects[effectIndex].MiscValue == static_cast<int32>(glyphId))
                        {
                            itemId = fields[0].Get<uint32>();
                            break;
                        }
                    }

                    if (itemId)
                        break;
                }
            } while (!itemId && result->NextRow());
        }
    }

    glyphItemCache[cacheKey] = itemId;
    return itemId;
}

void SendGlyphPackets(Player* requester, ChatMsg replyType, std::string const& botNameValue, std::string const& tokenValue)
{
    std::string const requestedBotName = Trim(botNameValue);
    std::string const token = Trim(tokenValue);
    Player* const bot = FindBotByName(requester, requestedBotName);

    std::string const effectiveBotName = bot ? bot->GetName() : requestedBotName;
    std::string const headerPayload = UrlEncodeField(effectiveBotName) + std::string(1, kFieldSeparator) + token;

    SendAddonPacket(requester, replyType, "GLYPHS_BEGIN", headerPayload);

    if (bot)
    {
        for (uint8 slot = 0; slot < MAX_GLYPH_SLOT_INDEX; ++slot)
        {
            uint32 const glyphId = bot->GetGlyph(slot);
            if (!glyphId)
                continue;

            GlyphPropertiesEntry const* const glyph = sGlyphPropertiesStore.LookupEntry(glyphId);
            uint32 const spellId = glyph ? glyph->SpellId : 0;
            uint32 const itemId = FindGlyphItemId(glyphId, spellId);

            std::ostringstream payload;
            payload << UrlEncodeField(bot->GetName())
                << kFieldSeparator << token
                << kFieldSeparator << static_cast<uint32>(slot + 1)
                << kFieldSeparator << itemId
                << kFieldSeparator << glyphId
                << kFieldSeparator << spellId
                << kFieldSeparator;

            SendAddonPacket(requester, replyType, "GLYPHS_ITEM", payload.str());
        }
    }

    SendAddonPacket(requester, replyType, "GLYPHS_END", headerPayload);
}

std::string NormalizeQuestMode(std::string const& mode)
{
    std::string normalized = ToUpper(Trim(mode));
    if (normalized != "INCOMPLETED" && normalized != "COMPLETED" && normalized != "ALL")
        normalized = "ALL";

    return normalized;
}

bool ShouldSendQuestForMode(std::string const& mode, bool completed)
{
    if (mode == "ALL")
        return true;

    if (mode == "COMPLETED")
        return completed;

    return !completed;
}

void AppendQuestEntry(std::vector<QuestEntryData>& entries, std::set<uint32>& seen, uint32 questId, bool completed, std::string const& mode)
{
    if (!questId || seen.find(questId) != seen.end())
        return;

    if (!ShouldSendQuestForMode(mode, completed))
        return;

    QuestEntryData entry;
    entry.questId = questId;
    entry.completed = completed;
    entries.push_back(entry);
    seen.insert(questId);
}

void SortQuestEntries(std::vector<QuestEntryData>& entries)
{
    std::sort(entries.begin(), entries.end(), [](QuestEntryData const& left, QuestEntryData const& right)
    {
        return left.questId < right.questId;
    });
}

std::vector<QuestEntryData> BuildQuestEntries(Player* bot, std::string const& mode)
{
    std::vector<QuestEntryData> entries;
    std::set<uint32> seen;
    if (!bot)
        return entries;

    for (uint16 slot = 0; slot < MAX_QUEST_LOG_SIZE; ++slot)
    {
        uint32 const questId = bot->GetQuestSlotQuestId(slot);
        if (!questId)
            continue;

        QuestStatus const status = bot->GetQuestStatus(questId);
        if (status == QUEST_STATUS_COMPLETE)
            AppendQuestEntry(entries, seen, questId, true, mode);
        else if (status == QUEST_STATUS_INCOMPLETE || status == QUEST_STATUS_FAILED)
            AppendQuestEntry(entries, seen, questId, false, mode);
    }

    if (!entries.empty())
    {
        SortQuestEntries(entries);
        return entries;
    }

    // Fallback DB uniquement si le quest log runtime est vide.
    // Certains forks stockent les quêtes actives avec un statut DB brut 0/1/3,
    // qui ne correspond pas toujours directement à l'enum runtime QuestStatus.

    QueryResult result = CharacterDatabase.Query(
        "SELECT quest, status FROM character_queststatus WHERE guid = {}",
        bot->GetGUID().GetCounter());

    if (!result)
        return entries;

    do
    {
        Field* const fields = result->Fetch();
        uint32 const questId = fields[0].Get<uint32>();
        uint8 const status = fields[1].Get<uint8>();

        bool completed = false;
        if (status == static_cast<uint8>(QUEST_STATUS_COMPLETE) || status == 1)
            completed = true;
        else if (status == static_cast<uint8>(QUEST_STATUS_INCOMPLETE) || status == static_cast<uint8>(QUEST_STATUS_FAILED) || status == 0 || status == 3)
            completed = false;
        else
            continue;

        AppendQuestEntry(entries, seen, questId, completed, mode);
    }
    while (result->NextRow());

    SortQuestEntries(entries);
    return entries;
}

void SendQuestPacketsForBot(Player* requester, ChatMsg replyType, Player* bot, std::string const& mode, std::string const& token)
{
    if (!requester || !bot)
        return;

    std::string const botName = bot->GetName();

    std::string const headerPayload = UrlEncodeField(botName) + std::string(1, kFieldSeparator) + token
        + std::string(1, kFieldSeparator) + mode;
    SendAddonPacket(requester, replyType, "QUESTS_BEGIN", headerPayload);

    std::vector<QuestEntryData> const entries = BuildQuestEntries(bot, mode);
    for (QuestEntryData const& entry : entries)
    {
        std::ostringstream payload;
        payload << UrlEncodeField(botName)
            << kFieldSeparator << token
            << kFieldSeparator << mode
            << kFieldSeparator << (entry.completed ? "C" : "I")
            << kFieldSeparator << entry.questId
            << kFieldSeparator << UrlEncodeField(std::to_string(entry.questId));

        SendAddonPacket(requester, replyType, "QUESTS_ITEM", payload.str());
    }

    SendAddonPacket(requester, replyType, "QUESTS_END", headerPayload);
}

void SendQuestPackets(Player* player, ChatMsg replyType, std::string const& modeValue, std::string const& botNameValue, std::string const& tokenValue)
{
    std::string const mode = NormalizeQuestMode(modeValue);
    std::string const botName = Trim(botNameValue);
    std::string const token = Trim(tokenValue);

    if (!botName.empty())
    {
        Player* const bot = FindBotByName(player, botName);
        if (bot)
            SendQuestPacketsForBot(player, replyType, bot, mode, token);

        SendAddonPacket(player, replyType, "QUESTS_DONE", token + std::string(1, kFieldSeparator) + mode);
        return;
    }

    for (Player* const bot : GetBridgeVisibleBots(player))
        SendQuestPacketsForBot(player, replyType, bot, mode, token);

    SendAddonPacket(player, replyType, "QUESTS_DONE", token + std::string(1, kFieldSeparator) + mode);
}

uint64 MixQuestProgressHash(uint64 hash, uint64 value)
{
    hash ^= value + kQuestProgressHashMixConstant + (hash << kQuestProgressHashLeftShift) +
            (hash >> kQuestProgressHashRightShift);
    return hash;
}

uint32 GetRequiredQuestMoney(Quest const* quest)
{
    int64 const money = quest->GetRewOrReqMoney();
    return money < 0 ? static_cast<uint32>(-money) : 0;
}

uint64 BuildQuestProgressFingerprint(Player* bot)
{
    if (!bot)
        return 0;

    uint64 hash = kQuestProgressHashSeed;
    QuestStatusMap const& questStatusMap = bot->getQuestStatusMap();

    for (uint16 slot = 0; slot < MAX_QUEST_LOG_SIZE; ++slot)
    {
        uint32 const questId = bot->GetQuestSlotQuestId(slot);
        hash = MixQuestProgressHash(hash, questId);

        if (!questId)
            continue;

        QuestStatus const status = bot->GetQuestStatus(questId);
        hash = MixQuestProgressHash(hash, static_cast<uint32>(status));

        auto const statusItr = questStatusMap.find(questId);
        if (statusItr == questStatusMap.end())
            continue;

        QuestStatusData const& progress = statusItr->second;

        for (uint8 i = 0; i < QUEST_OBJECTIVES_COUNT; ++i)
            hash = MixQuestProgressHash(hash, progress.CreatureOrGOCount[i]);

        for (uint8 i = 0; i < QUEST_ITEM_OBJECTIVES_COUNT; ++i)
            hash = MixQuestProgressHash(hash, progress.ItemCount[i]);

        hash = MixQuestProgressHash(hash, progress.PlayerCount);
        hash = MixQuestProgressHash(hash, progress.Explored ? 1 : 0);

        Quest const* const quest = sObjectMgr->GetQuestTemplate(questId);
        if (quest)
        {
            if (uint32 const requiredMoney = GetRequiredQuestMoney(quest))
                hash = MixQuestProgressHash(hash, std::min(bot->GetMoney(), requiredMoney));

            uint32 const factionId = quest->GetRepObjectiveFaction();

            if (factionId)
            {
                int32 const standing = bot->GetReputationMgr().GetReputation(factionId);

                int32 const required = quest->GetRepObjectiveValue();
                hash = MixQuestProgressHash(hash, factionId);
                hash = MixQuestProgressHash(hash, static_cast<uint32>(std::min(standing, required)));
            }
        }
    }

    return hash;
}

using QuestProgressPackets = std::vector<std::pair<std::string, std::string>>;
bool AppendQuestProgressPacket(QuestProgressPackets& packets, std::string const& opcode, std::string const& payload)
{
    if (!IsAddonPacketWithinBudget(opcode, payload))
        return false;

    packets.emplace_back(opcode, payload);
    return true;
}

bool AppendQuestProgressObjectivePacket(QuestProgressPackets& packets, std::string const& botName,
                                        std::string const& token, uint32 questId, char objectiveType, uint8 sourceSlot,
                                        uint32 objectiveId, uint32 current, uint32 required)
{
    if (!required)
        return true;

    current = std::min(current, required);

    std::ostringstream payload;
    payload << UrlEncodeField(botName)
        << kFieldSeparator << token
        << kFieldSeparator << questId
        << kFieldSeparator << objectiveType
        << kFieldSeparator << static_cast<uint32>(sourceSlot)
        << kFieldSeparator << objectiveId
        << kFieldSeparator << current
        << kFieldSeparator << required;

    return AppendQuestProgressPacket(packets, "QUEST_PROGRESS_OBJECTIVE", payload.str());
}

bool BuildQuestProgressSnapshot(Player* bot, std::string const& token, QuestProgressPackets& packets)
{
    if (!bot)
        return false;

    std::string const botName = bot->GetName();
    std::string const headerPayload = UrlEncodeField(botName) + std::string(1, kFieldSeparator) + token;

    QuestStatusMap const& questStatusMap = bot->getQuestStatusMap();

    if (!AppendQuestProgressPacket(packets, "QUEST_PROGRESS_BEGIN",
                                   headerPayload + std::string(1, kFieldSeparator) + bot->GetGUID().ToString()))
        return false;

    for (uint16 slot = 0; slot < MAX_QUEST_LOG_SIZE; ++slot)
    {
        uint32 const questId = bot->GetQuestSlotQuestId(slot);
        if (!questId)
            continue;

        QuestStatus const status = bot->GetQuestStatus(questId);
        if (status != QUEST_STATUS_INCOMPLETE &&
            status != QUEST_STATUS_COMPLETE &&
            status != QUEST_STATUS_FAILED)
            continue;

        std::ostringstream payload;
        payload << UrlEncodeField(botName)
            << kFieldSeparator << token
            << kFieldSeparator << questId
            << kFieldSeparator
            << (status == QUEST_STATUS_COMPLETE ? "C" :
                status == QUEST_STATUS_FAILED ? "F" : "I");

        if (!AppendQuestProgressPacket(packets, "QUEST_PROGRESS_QUEST", payload.str()))
            return false;

        Quest const* const quest = sObjectMgr->GetQuestTemplate(questId);
        if (!quest)
            continue;

        auto const statusItr = questStatusMap.find(questId);
        if (statusItr == questStatusMap.end())
            continue;

        QuestStatusData const& progress = statusItr->second;

        for (uint8 i = 0; i < QUEST_OBJECTIVES_COUNT; ++i)
        {
            int32 const targetId = quest->RequiredNpcOrGo[i];
            uint32 const required = quest->RequiredNpcOrGoCount[i];

            if (!targetId || !required)
                continue;

            char const objectiveType = targetId > 0 ? 'm' : 'o';
            uint32 const objectiveId = targetId > 0
                ? static_cast<uint32>(targetId)
                : static_cast<uint32>(-targetId);

            if (!AppendQuestProgressObjectivePacket(packets, botName, token, questId, objectiveType, i + 1, objectiveId,
                                                    progress.CreatureOrGOCount[i], required))
                return false;
        }

        for (uint8 i = 0; i < QUEST_ITEM_OBJECTIVES_COUNT; ++i)
        {
            uint32 const itemId = quest->RequiredItemId[i];
            uint32 const required = quest->RequiredItemCount[i];

            if (!itemId || !required)
                continue;

            if (!AppendQuestProgressObjectivePacket(packets, botName, token, questId, 'i', i + 1, itemId,
                                                    progress.ItemCount[i], required))
                return false;
        }

        uint32 const requiredMoney = GetRequiredQuestMoney(quest);
        if (requiredMoney && !AppendQuestProgressObjectivePacket(packets, botName, token, questId, 'g', 1, 0,
                                                                 bot->GetMoney(), requiredMoney))
            return false;

        uint32 const requiredPlayerKills = quest->GetPlayersSlain();

        if (requiredPlayerKills && !AppendQuestProgressObjectivePacket(packets, botName, token, questId, 'p', 1, 0,
                                                                       progress.PlayerCount, requiredPlayerKills))
            return false;

        if (quest->HasSpecialFlag(QUEST_SPECIAL_FLAGS_EXPLORATION_OR_EVENT) &&
            !AppendQuestProgressObjectivePacket(packets, botName, token, questId, 'e', 1, 0,
                                                progress.Explored ? 1 : 0, 1))
            return false;

        uint32 const factionId = quest->GetRepObjectiveFaction();

        if (factionId)
        {
            int32 const standing = bot->GetReputationMgr().GetReputation(factionId);
            int32 const required = quest->GetRepObjectiveValue();

            std::ostringstream payload;
            payload << UrlEncodeField(botName)
                << kFieldSeparator << token
                << kFieldSeparator << questId
                << kFieldSeparator << 'r'
                << kFieldSeparator << 1
                << kFieldSeparator << factionId
                << kFieldSeparator << std::min(standing, required)
                << kFieldSeparator << required
                << kFieldSeparator << (standing >= required ? 1 : 0);

            if (!AppendQuestProgressPacket(packets, "QUEST_PROGRESS_OBJECTIVE", payload.str()))
                return false;
        }
    }

    return AppendQuestProgressPacket(packets, "QUEST_PROGRESS_END", headerPayload);
}

void SendQuestProgressSnapshot(Player* requester, ChatMsg replyType, QuestProgressPackets const& packets)
{
    for (auto const& packet : packets)
        SendAddonPacket(requester, replyType, packet.first, packet.second);
}

// Group hooks can run on map workers. Drain departures before a new WATCH can replace an old one.
void ApplyQuestProgressRemovals()
{
    std::pair<ObjectGuid, ObjectGuid> removal;
    while (gQuestProgressRemovals.next(removal))
    {
        auto const& [groupGuid, playerGuid] = removal;
        for (auto it = gQuestProgressWatches.begin(); it != gQuestProgressWatches.end();)
        {
            auto& watch = it->second;
            if (!groupGuid || watch.GroupGuid == groupGuid)
            {
                if (!playerGuid || watch.BotGuid == playerGuid)
                    watch.Subscribers.clear();
                else
                    std::erase_if(watch.Subscribers, [&](QuestProgressSubscriber const& subscriber)
                                  { return subscriber.RequesterGuid == playerGuid; });
            }

            if (watch.Subscribers.empty())
                it = gQuestProgressWatches.erase(it);
            else
                ++it;
        }
    }
}

void RegisterQuestProgressWatch(Player* requester, ChatMsg replyType, Player* bot, std::string const& requestToken)
{
    if (!requester || !bot)
        return;

    Group* const botGroup = bot->GetGroup();
    if (!botGroup || requester->GetGroup() != botGroup)
        return;

    uint64 const fingerprint = BuildQuestProgressFingerprint(bot);
    auto const expiresAt = std::chrono::steady_clock::now() + kQuestProgressWatchLifetime;

    ApplyQuestProgressRemovals();
    gHasQuestProgressWatches = true;
    QuestProgressWatchState& watch = gQuestProgressWatches[ToLower(bot->GetName())];
    if (watch.BotGuid != bot->GetGUID() || watch.GroupGuid != botGroup->GetGUID())
    {
        watch.Subscribers.clear();
        watch.BotGuid = bot->GetGUID();
        watch.GroupGuid = botGroup->GetGUID();
        watch.ElapsedMs = 0;
    }

    for (QuestProgressSubscriber& subscriber : watch.Subscribers)
    {
        if (subscriber.RequesterGuid == requester->GetGUID())
        {
            subscriber.ReplyType = replyType;
            subscriber.LastFingerprint = fingerprint;
            subscriber.RequestToken = requestToken;
            subscriber.ExpiresAt = expiresAt;
            return;
        }
    }

    QuestProgressSubscriber subscriber;
    subscriber.RequesterGuid = requester->GetGUID();
    subscriber.ReplyType = replyType;
    subscriber.LastFingerprint = fingerprint;
    subscriber.RequestToken = requestToken;
    subscriber.ExpiresAt = expiresAt;
    watch.Subscribers.push_back(subscriber);
}

bool TryUnregisterQuestProgressWatch(Player* requester, std::string const& botName, std::string const& requestToken)
{
    if (!requester)
        return false;

    auto const it = gQuestProgressWatches.find(ToLower(botName));
    if (it == gQuestProgressWatches.end())
        return false;

    auto& subscribers = it->second.Subscribers;
    ObjectGuid const requesterGuid = requester->GetGUID();
    auto const match = std::find_if(subscribers.begin(), subscribers.end(),
        [&](QuestProgressSubscriber const& subscriber)
        {
            return subscriber.RequesterGuid == requesterGuid && subscriber.RequestToken == requestToken;
        });
    if (match == subscribers.end())
        return false;

    subscribers.erase(match);
    if (subscribers.empty())
        gQuestProgressWatches.erase(it);

    return true;
}

Player* FindQuestProgressBotByName(Player* requester, std::string const& botName)
{
    if (!requester)
        return nullptr;

    std::string const wantedName = Trim(botName);
    if (wantedName.empty())
        return nullptr;

    // Group members may observe eligible Playerbots even when another account controls them.
    if (Group* const group = requester->GetGroup())
    {
        for (GroupReference* ref = group->GetFirstMember();
             ref != nullptr;
             ref = ref->next())
        {
            Player* const member = ref->GetSource();

            if (member &&
                member != requester &&
                member->GetName() == wantedName &&
                member->GetGroup() == group &&
                member->IsInWorld() &&
                member->GetSession() &&
                GetBotAI(member) &&
                !IsSelfBot(member))
                return member;
        }
    }

    // Preserve existing visibility rules for non-group GETs.
    return FindBotByName(requester, wantedName);
}

bool CanReadQuestProgress(Player* requester, Player* bot)
{
    if (!requester || !bot || requester == bot ||
        !requester->IsInWorld() ||
        !requester->GetSession() ||
        requester->GetSession()->IsSocketClosed() ||
        !bot->GetSession() ||
        !bot->IsInWorld() ||
        IsSelfBot(bot))
        return false;

    PlayerbotAI* const botAI = GetBotAI(bot);
    if (!botAI)
        return false;

    // Party membership grants read-only quest observation.
    // It does not grant permission to control the bot.
    if (IsBotInRequesterGroup(requester, bot))
        return true;

    // Outside the group, preserve normal bot security rules.
    return botAI->GetSecurity() && botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester);
}

void SendQuestProgressPackets(Player* requester, ChatMsg replyType, std::string const& botNameValue,
                              std::string const& token, bool watch)
{
    if (!requester)
        return;

    Player* const bot = FindQuestProgressBotByName(requester, botNameValue);

    if (!CanReadQuestProgress(requester, bot) || (watch && !IsBotInRequesterGroup(requester, bot)))
    {
        SendAddonPacket(requester, replyType, "QUEST_PROGRESS_END",
                        UrlEncodeField(botNameValue) + std::string(1, kFieldSeparator) + token +
                            std::string(1, kFieldSeparator) + "NO_BOT");
        return;
    }

    QuestProgressPackets packets;

    if (!BuildQuestProgressSnapshot(bot, token, packets))
    {
        SendProtocolError(requester, replyType, "GET", "QUEST_PROGRESS", token, "SNAPSHOT_TOO_LONG");
        return;
    }

    if (watch)
        RegisterQuestProgressWatch(requester, replyType, bot, token);

    SendQuestProgressSnapshot(requester, replyType, packets);
}

std::string MakeQuestProgressPushToken(Player* bot)
{
    ++gQuestProgressPushSequence;
    return "qpp" + std::to_string(bot->GetGUID().GetCounter()) + "x" + std::to_string(gQuestProgressPushSequence);
}

void UpdateQuestProgressWatch(std::string const& botNameKey, QuestProgressWatchState& watch)
{
    Player* const bot = ObjectAccessor::FindConnectedPlayer(watch.BotGuid);
    if (!bot || !bot->GetSession() || !bot->GetGroup() || bot->GetGroup()->GetGUID() != watch.GroupGuid ||
        !GetBotAI(bot) || IsSelfBot(bot) || ToLower(bot->GetName()) != botNameKey)
    {
        watch.Subscribers.clear();
        return;
    }

    auto const now = std::chrono::steady_clock::now();
    QuestProgressPackets packets;
    std::optional<uint64> fingerprint;

    for (auto subscriberItr = watch.Subscribers.begin(); subscriberItr != watch.Subscribers.end();)
    {
        Player* const requester = ObjectAccessor::FindConnectedPlayer(subscriberItr->RequesterGuid);

        if (now >= subscriberItr->ExpiresAt || !requester || !requester->GetSession() ||
            requester->GetSession()->IsSocketClosed() || requester->GetGroup() != bot->GetGroup())
        {
            subscriberItr = watch.Subscribers.erase(subscriberItr);
            continue;
        }

        // Keep the watch during a map transfer and catch up once both players are back in world.
        if (bot->IsInWorld() && requester->IsInWorld())
        {
            if (!fingerprint)
                fingerprint = BuildQuestProgressFingerprint(bot);
            if (*fingerprint != subscriberItr->LastFingerprint)
            {
                if (packets.empty() && !BuildQuestProgressSnapshot(bot, MakeQuestProgressPushToken(bot), packets))
                    return;

                SendQuestProgressSnapshot(requester, subscriberItr->ReplyType, packets);
                subscriberItr->LastFingerprint = *fingerprint;
            }
        }

        ++subscriberItr;
    }
}

class QuestProgressGroupScript final : public GroupScript
{
public:
    QuestProgressGroupScript() : GroupScript("QuestProgressGroupScript")
    {
    }

    void OnRemoveMember(Group* group, ObjectGuid guid, RemoveMethod, ObjectGuid, char const*) override
    {
        if (gHasQuestProgressWatches)
            gQuestProgressRemovals.add({group->GetGUID(), guid});
    }

    void OnDisband(Group* group) override
    {
        if (gHasQuestProgressWatches)
            gQuestProgressRemovals.add({group->GetGUID(), ObjectGuid::Empty});
    }
};

class QuestProgressWorldScript final : public WorldScript
{
public:
    QuestProgressWorldScript() : WorldScript("QuestProgressWorldScript")
    {
    }

    void OnAfterConfigLoad(bool /*reload*/) override
    {
        gQuestProgressPushEnabled = sConfigMgr->GetOption<bool>("MultiBotBridge.QuestProgress.Push.Enable", false);
        if (!gQuestProgressPushEnabled)
        {
            gHasQuestProgressWatches = false;
            gQuestProgressWatches.clear();
            ApplyQuestProgressRemovals();
        }
    }

    void OnUpdate(uint32 diff) override
    {
        if (!gHasQuestProgressWatches)
            return;

        ApplyQuestProgressRemovals();
        for (auto it = gQuestProgressWatches.begin(); it != gQuestProgressWatches.end();)
        {
            auto& watch = it->second;
            watch.ElapsedMs += diff;
            if (watch.ElapsedMs >= kQuestProgressWatchIntervalMs)
            {
                watch.ElapsedMs = 0;
                UpdateQuestProgressWatch(it->first, watch);
            }

            if (watch.Subscribers.empty())
                it = gQuestProgressWatches.erase(it);
            else
                ++it;
        }
        gHasQuestProgressWatches = !gQuestProgressWatches.empty();
    }
};

void AppendGameObjectUnitLines(PlayerbotAI* botAI, std::vector<std::string>& lines, std::string const& title, std::string const& valueName)
{
    lines.push_back(title);
    if (!botAI || !botAI->GetAiObjectContext())
        return;

    AiObjectContext* const context = botAI->GetAiObjectContext();
    GuidVector const units = *context->GetValue<GuidVector>(valueName);
    for (ObjectGuid const guid : units)
        if (Unit* const unit = botAI->GetUnit(guid))
            lines.push_back(unit->GetNameForLocaleIdx(sWorld->GetDefaultDbcLocale()));
}

void AppendGameObjectLines(PlayerbotAI* botAI, std::vector<std::string>& lines, std::string const& title, std::string const& valueName)
{
    lines.push_back(title);
    if (!botAI || !botAI->GetAiObjectContext())
        return;

    AiObjectContext* const context = botAI->GetAiObjectContext();
    GuidVector const objects = *context->GetValue<GuidVector>(valueName);
    for (ObjectGuid const guid : objects)
        if (GameObject* const go = botAI->GetGameObject(guid))
            lines.push_back(ChatHelper::FormatGameobject(go));
}

std::vector<std::string> BuildGameObjectResultLines(Player* bot)
{
    std::vector<std::string> lines;
    PlayerbotAI* const botAI = sPlayerbotsMgr.GetPlayerbotAI(bot);
    AppendGameObjectUnitLines(botAI, lines, "--- Targets ---", "possible targets");
    AppendGameObjectUnitLines(botAI, lines, "--- Targets (All) ---", "all targets");
    AppendGameObjectUnitLines(botAI, lines, "--- NPCs ---", "nearest npcs");
    AppendGameObjectUnitLines(botAI, lines, "--- Corpses ---", "nearest corpses");
    AppendGameObjectLines(botAI, lines, "--- Game objects ---", "nearest game objects");
    return lines;
}

void SendGameObjectPacketsForBot(Player* requester, ChatMsg replyType, Player* bot, std::string const& token)
{
    if (!requester || !bot)
        return;

    std::string const botName = bot->GetName();
    std::string const headerPayload = UrlEncodeField(botName) + std::string(1, kFieldSeparator) + token;
    SendAddonPacket(requester, replyType, "GAMEOBJECTS_BEGIN", headerPayload);

    for (std::string const& line : BuildGameObjectResultLines(bot))
        SendAddonPacket(requester, replyType, "GAMEOBJECTS_ITEM", headerPayload + std::string(1, kFieldSeparator) + UrlEncodeField(line));

    SendAddonPacket(requester, replyType, "GAMEOBJECTS_END", headerPayload);
}

void SendGameObjectPackets(Player* player, ChatMsg replyType, std::string const& botNameValue, std::string const& tokenValue)
{
    std::string const botName = Trim(botNameValue);
    std::string const token = Trim(tokenValue);

    if (!botName.empty())
    {
        if (Player* const bot = FindBotByName(player, botName))
            SendGameObjectPacketsForBot(player, replyType, bot, token);
        SendAddonPacket(player, replyType, "GAMEOBJECTS_DONE", token);
        return;
    }

    for (Player* const bot : GetBridgeVisibleBots(player))
        SendGameObjectPacketsForBot(player, replyType, bot, token);

    SendAddonPacket(player, replyType, "GAMEOBJECTS_DONE", token);
}

static bool CompareSpellbookEntries(SpellbookEntryData const& left, SpellbookEntryData const& right)
{
    if (left.schoolMask != right.schoolMask)
        return left.schoolMask > right.schoolMask;

    if (left.spellName != right.spellName)
        return left.spellName > right.spellName;

    return left.spellId < right.spellId;
}

bool IsSpellbookChainIgnored(std::set<uint32> const& skipSpells, uint32 spellId)
{
    uint32 const chainId = sSpellMgr->GetFirstSpellInChain(spellId);
    return std::any_of(skipSpells.begin(), skipSpells.end(), [chainId](uint32 skippedId)
    {
        return sSpellMgr->GetFirstSpellInChain(skippedId) == chainId;
    });
}

void AllowSpellbookChain(std::set<uint32>& skipSpells, uint32 spellId)
{
    // An earlier snapshot may have exposed a lower rank of the same spell.
    uint32 const chainId = sSpellMgr->GetFirstSpellInChain(spellId);
    for (auto it = skipSpells.begin(); it != skipSpells.end();)
    {
        if (sSpellMgr->GetFirstSpellInChain(*it) == chainId)
            it = skipSpells.erase(it);
        else
            ++it;
    }
}

std::vector<SpellbookEntryData> BuildSpellbookEntries(Player* bot)
{
    std::vector<SpellbookEntryData> entries;
    if (!bot)
        return entries;

    std::map<uint32, std::size_t> indexByChain;

    for (PlayerSpellMap::const_iterator it = bot->GetSpellMap().begin(); it != bot->GetSpellMap().end(); ++it)
    {
        if (!it->second)
            continue;

        if (it->second->State == PLAYERSPELL_REMOVED || !it->second->Active)
            continue;

        if (!(it->second->specMask & bot->GetActiveSpecMask()))
            continue;

        SpellInfo const* const spellInfo = sSpellMgr->GetSpellInfo(it->first);
        if (!spellInfo || spellInfo->IsPassive() || !spellInfo->SpellName[0])
            continue;

        if (IsSpellbookExcludedSpell(it->first))
            continue;

        std::string const spellName = spellInfo->SpellName[0];
        if (spellName.empty())
            continue;

        // Unranked spells use their own ID. Only eligible learned ranks compete.
        uint32 const chainId = sSpellMgr->GetFirstSpellInChain(it->first);
        auto const slot = indexByChain.emplace(chainId, entries.size());
        if (slot.second)
            entries.emplace_back();

        SpellbookEntryData& entry = entries[slot.first->second];
        if (!slot.second)
        {
            uint8 const rank = sSpellMgr->GetSpellRank(it->first);
            uint8 const currentRank = sSpellMgr->GetSpellRank(entry.spellId);
            if (rank < currentRank || (rank == currentRank && it->first >= entry.spellId))
                continue;
        }

        entry.spellId = it->first;
        entry.schoolMask = spellInfo->SchoolMask;
        entry.spellName = spellName;
    }

    std::sort(entries.begin(), entries.end(), CompareSpellbookEntries);
    return entries;
}

struct ProfessionRecipeEntryData
{
    uint32 spellId = 0;
    std::string spellName;
    uint32 itemId = 0;
    std::string difficulty;
    uint32 craftable = 0;
    std::string materials;
};

std::map<uint32, uint32> BuildBotInventoryItemCounts(Player* bot)
{
    std::map<uint32, uint32> counts;
    PlayerbotAI* const botAI = sPlayerbotsMgr.GetPlayerbotAI(bot);
    if (!botAI)
        return counts;

    std::vector<Item*> const items = botAI->GetInventoryItems();
    for (Item* const item : items)
    {
        if (!item)
            continue;

        ItemTemplate const* const proto = item->GetTemplate();
        if (!proto)
            continue;

        counts[proto->ItemId] += item->GetCount();
    }

    return counts;
}

std::string GetRecipeDifficulty(Player* bot, SkillLineAbilityEntry const* skillLine)
{
    if (!bot || !skillLine || !skillLine->SkillLine)
        return "";

    uint32 const grayLevel = skillLine->TrivialSkillLineRankHigh;
    uint32 const greenLevel = (skillLine->TrivialSkillLineRankHigh + skillLine->MinSkillLineRank) / 2;
    uint32 const yellowLevel = skillLine->MinSkillLineRank;
    uint32 const skillValue = bot->GetSkillValue(skillLine->SkillLine);

    if (skillValue >= grayLevel)
        return "gray";
    if (skillValue >= greenLevel)
        return "green";
    if (skillValue >= yellowLevel)
        return "yellow";
    return "orange";
}

std::string BuildRecipeMaterialsPayload(SpellInfo const* spellInfo, std::map<uint32, uint32> const& itemCounts, uint32& craftable)
{
    std::ostringstream materials;
    bool first = true;
    bool hasReagents = false;
    craftable = 0;

    for (uint32 index = 0; index < MAX_SPELL_REAGENTS; ++index)
    {
        if (spellInfo->Reagent[index] <= 0 || spellInfo->ReagentCount[index] <= 0)
            continue;

        uint32 const itemId = static_cast<uint32>(spellInfo->Reagent[index]);
        uint32 const required = spellInfo->ReagentCount[index];
        uint32 const available = itemCounts.count(itemId) ? itemCounts.at(itemId) : 0;
        uint32 const possible = required ? available / required : 0;

        if (!hasReagents || craftable > possible)
            craftable = possible;
        hasReagents = true;

        if (!first)
            materials << ';';
        first = false;
        materials << itemId << ':' << required << ':' << available;
    }

    if (!hasReagents)
        craftable = 0;

    return materials.str();
}

bool BotHasRecipeRequiredTools(Player* bot, SpellInfo const* spellInfo)
{
    if (!bot || !spellInfo)
        return false;

    for (uint32 index = 0; index < 2; ++index)
    {
        if (spellInfo->Totem[index] && !bot->HasItemCount(spellInfo->Totem[index]))
            return false;

        if (spellInfo->TotemCategory[index] && !bot->HasItemTotemCategory(spellInfo->TotemCategory[index]))
            return false;
    }

    return true;
}

uint32 GetRecipeCreatedItemId(SpellInfo const* spellInfo)
{
    if (!spellInfo)
        return 0;

    for (uint32 effectIndex = 0; effectIndex < MAX_SPELL_EFFECTS; ++effectIndex)
        if (spellInfo->Effects[effectIndex].Effect == SPELL_EFFECT_CREATE_ITEM && spellInfo->Effects[effectIndex].ItemType > 0)
            return spellInfo->Effects[effectIndex].ItemType;

    return 0;
}

bool IsKnownActiveBotSpell(Player* bot, uint32 spellId)
{
    if (!bot || !spellId)
        return false;

    PlayerSpellMap::const_iterator const it = bot->GetSpellMap().find(spellId);
    if (it == bot->GetSpellMap().end() || !it->second)
        return false;

    if (it->second->State == PLAYERSPELL_REMOVED || !it->second->Active)
        return false;

    return (it->second->specMask & bot->GetActiveSpecMask()) != 0;
}

std::string GetSpellCastFailureReason(SpellCastResult result)
{
    switch (result)
    {
        case SPELL_CAST_OK:
            return "OK";
        case SPELL_FAILED_REQUIRES_SPELL_FOCUS:
            return "REQUIRES_SPELL_FOCUS";
        case SPELL_FAILED_REQUIRES_AREA:
            return "REQUIRES_AREA";
        case SPELL_FAILED_EQUIPPED_ITEM_CLASS:
        case SPELL_FAILED_EQUIPPED_ITEM_CLASS_MAINHAND:
        case SPELL_FAILED_EQUIPPED_ITEM_CLASS_OFFHAND:
        case SPELL_FAILED_TOTEM_CATEGORY:
        case SPELL_FAILED_TOTEMS:
            return "MISSING_TOOLS";
        case SPELL_FAILED_REAGENTS:
        case SPELL_FAILED_NEED_MORE_ITEMS:
            return "NO_MATERIALS";
        case SPELL_FAILED_MOVING:
            return "MOVING";
        case SPELL_FAILED_NOT_STANDING:
            return "NOT_STANDING";
        case SPELL_FAILED_NOT_READY:
        case SPELL_FAILED_SPELL_IN_PROGRESS:
            return "NOT_READY";
        case SPELL_FAILED_OUT_OF_RANGE:
            return "OUT_OF_RANGE";
        case SPELL_FAILED_NOT_TRADING:
            return "NO_TRADE";
        case SPELL_FAILED_ITEM_ALREADY_ENCHANTED:
            return "ALREADY_ENCHANTED";
        case SPELL_FAILED_NOT_TRADEABLE:
            return "NOT_TRADEABLE";
        case SPELL_FAILED_BAD_TARGETS:
        case SPELL_FAILED_ITEM_ENCHANT_TRADE_WINDOW:
            return "BAD_TARGET";
        case SPELL_FAILED_AFFECTING_COMBAT:
            return "IN_COMBAT";
        case SPELL_FAILED_TRY_AGAIN:
            return "TRY_AGAIN";
        default:
            std::ostringstream reason;
            reason << "CAST_FAILED_" << static_cast<uint32>(result);
            return reason.str();
    }
}

std::string ValidateProfessionRecipeCraft(Player* bot, uint32 skillId, uint32 spellId, uint32 expectedItemId, uint32& actualItemId)
{
    actualItemId = expectedItemId;

    if (!bot)
        return "NO_BOT";

    PlayerbotAI* const botAI = sPlayerbotsMgr.GetPlayerbotAI(bot);
    if (!botAI)
        return "NO_AI";

    if (!skillId || !spellId)
        return "BAD_REQUEST";

    if (!IsKnownActiveBotSpell(bot, spellId))
        return "UNKNOWN_RECIPE";

    SkillLineAbilityEntry const* const skillLine = GetSkillLineAbilityForSpell(spellId);
    if (!skillLine || skillLine->SkillLine != skillId)
        return "SKILL_MISMATCH";

    SpellInfo const* const spellInfo = sSpellMgr->GetSpellInfo(spellId);
    if (!spellInfo || spellInfo->IsPassive())
        return "BAD_RECIPE";

    actualItemId = GetRecipeCreatedItemId(spellInfo);
    if (expectedItemId && actualItemId && expectedItemId != actualItemId)
        return "ITEM_MISMATCH";

    if (!BotHasRecipeRequiredTools(bot, spellInfo))
        return "MISSING_TOOLS";

    uint32 craftable = 0;
    BuildRecipeMaterialsPayload(spellInfo, BuildBotInventoryItemCounts(bot), craftable);
    if (!craftable)
        return "NO_MATERIALS";

    return "OK";
}


// MB_CRAFT_RECIPE_TARGET_V1_BEGIN
bool ProfessionRecipeRequiresExactItemTarget(SpellInfo const* spellInfo)
{
    if (!spellInfo)
        return false;

    for (uint32 effectIndex = 0; effectIndex < MAX_SPELL_EFFECTS; ++effectIndex)
        if (spellInfo->Effects[effectIndex].Effect == SPELL_EFFECT_OPEN_LOCK)
            return false;

    return (spellInfo->Targets & TARGET_FLAG_ITEM) != 0 ||
        (spellInfo->Targets & TARGET_FLAG_GAMEOBJECT_ITEM) != 0;
}

bool IsAllowedProfessionRecipeTargetPosition(uint32 bag, uint32 slot)
{
    if (bag == INVENTORY_SLOT_BAG_0)
    {
        bool const equipment = slot >= EQUIPMENT_SLOT_START && slot < EQUIPMENT_SLOT_END;
        bool const backpack = slot >= INVENTORY_SLOT_ITEM_START && slot < INVENTORY_SLOT_ITEM_END;
        return equipment || backpack;
    }

    return bag >= INVENTORY_SLOT_BAG_START && bag < INVENTORY_SLOT_BAG_END;
}

struct CraftRecipeRateState
{
    std::deque<std::chrono::steady_clock::time_point> requests;
    std::deque<std::pair<std::string, std::chrono::steady_clock::time_point>> recentTokens;
};

std::map<std::string, CraftRecipeRateState> sCraftRecipeRateStates;

void PruneCraftRecipeRateState(CraftRecipeRateState& state, std::chrono::steady_clock::time_point const now)
{
    while (!state.requests.empty() && now - state.requests.front() >= kCraftRecipeRateWindow)
        state.requests.pop_front();
    while (!state.recentTokens.empty() && now - state.recentTokens.front().second >= kCraftRecipeReplayTtl)
        state.recentTokens.pop_front();
    while (state.recentTokens.size() > kCraftRecipeMaxRecentTokens)
        state.recentTokens.pop_front();
}

bool ConsumeCraftRecipeRateLimit(Player* requester)
{
    if (!requester)
        return false;

    std::chrono::steady_clock::time_point const now = std::chrono::steady_clock::now();
    std::string const key = requester->GetName();
    auto stateIt = sCraftRecipeRateStates.find(key);

    if (stateIt == sCraftRecipeRateStates.end())
    {
        if (sCraftRecipeRateStates.size() >= kCraftRecipeMaxRequesterStates)
        {
            for (auto it = sCraftRecipeRateStates.begin(); it != sCraftRecipeRateStates.end();)
            {
                PruneCraftRecipeRateState(it->second, now);
                if (it->second.requests.empty() && it->second.recentTokens.empty())
                    it = sCraftRecipeRateStates.erase(it);
                else
                    ++it;
            }
        }

        if (sCraftRecipeRateStates.size() >= kCraftRecipeMaxRequesterStates)
            return false;

        stateIt = sCraftRecipeRateStates.emplace(key, CraftRecipeRateState()).first;
    }

    CraftRecipeRateState& state = stateIt->second;
    PruneCraftRecipeRateState(state, now);
    if (state.requests.size() >= kCraftRecipeRateLimit)
        return false;

    state.requests.push_back(now);
    return true;
}

bool RegisterCraftRecipeToken(Player* requester, std::string const& token)
{
    if (!requester || !IsValidRequestToken(token))
        return false;

    std::chrono::steady_clock::time_point const now = std::chrono::steady_clock::now();
    auto stateIt = sCraftRecipeRateStates.find(requester->GetName());
    if (stateIt == sCraftRecipeRateStates.end())
        return false;

    CraftRecipeRateState& state = stateIt->second;
    PruneCraftRecipeRateState(state, now);

    for (auto const& entry : state.recentTokens)
        if (entry.first == token)
            return false;

    state.recentTokens.push_back({token, now});
    while (state.recentTokens.size() > kCraftRecipeMaxRecentTokens)
        state.recentTokens.pop_front();
    return true;
}

struct CraftRecipeTargetRateState
{
    std::deque<std::chrono::steady_clock::time_point> requests;
    std::deque<std::pair<std::string, std::chrono::steady_clock::time_point>> recentTokens;
};

std::map<std::string, CraftRecipeTargetRateState> sCraftRecipeTargetRateStates;

void PruneCraftRecipeTargetRateState(CraftRecipeTargetRateState& state, std::chrono::steady_clock::time_point const now)
{
    while (!state.requests.empty() && now - state.requests.front() >= kCraftRecipeTargetRateWindow)
        state.requests.pop_front();
    while (!state.recentTokens.empty() && now - state.recentTokens.front().second >= kCraftRecipeTargetReplayTtl)
        state.recentTokens.pop_front();
    while (state.recentTokens.size() > kCraftRecipeTargetMaxRecentTokens)
        state.recentTokens.pop_front();
}

bool ConsumeCraftRecipeTargetRateLimit(Player* requester)
{
    if (!requester)
        return false;

    std::chrono::steady_clock::time_point const now = std::chrono::steady_clock::now();
    std::string const key = requester->GetName();
    auto stateIt = sCraftRecipeTargetRateStates.find(key);

    if (stateIt == sCraftRecipeTargetRateStates.end())
    {
        if (sCraftRecipeTargetRateStates.size() >= kCraftRecipeTargetMaxRequesterStates)
        {
            for (auto it = sCraftRecipeTargetRateStates.begin(); it != sCraftRecipeTargetRateStates.end();)
            {
                PruneCraftRecipeTargetRateState(it->second, now);
                if (it->second.requests.empty() && it->second.recentTokens.empty())
                    it = sCraftRecipeTargetRateStates.erase(it);
                else
                    ++it;
            }
        }

        if (sCraftRecipeTargetRateStates.size() >= kCraftRecipeTargetMaxRequesterStates)
            return false;

        stateIt = sCraftRecipeTargetRateStates.emplace(key, CraftRecipeTargetRateState()).first;
    }

    CraftRecipeTargetRateState& state = stateIt->second;
    PruneCraftRecipeTargetRateState(state, now);
    if (state.requests.size() >= kCraftRecipeTargetRateLimit)
        return false;

    state.requests.push_back(now);
    return true;
}

bool RegisterCraftRecipeTargetToken(Player* requester, std::string const& token)
{
    if (!requester || !IsValidRequestToken(token))
        return false;

    std::chrono::steady_clock::time_point const now = std::chrono::steady_clock::now();
    auto stateIt = sCraftRecipeTargetRateStates.find(requester->GetName());
    if (stateIt == sCraftRecipeTargetRateStates.end())
        return false;

    CraftRecipeTargetRateState& state = stateIt->second;
    PruneCraftRecipeTargetRateState(state, now);

    for (auto const& entry : state.recentTokens)
        if (entry.first == token)
            return false;

    state.recentTokens.push_back({token, now});
    while (state.recentTokens.size() > kCraftRecipeTargetMaxRecentTokens)
        state.recentTokens.pop_front();
    return true;
}

std::string CastProfessionRecipeTarget(Player* bot, uint32 spellId, Item* targetItem)
{
    if (!bot || !spellId || !targetItem)
        return "BAD_REQUEST";

    PlayerbotAI* const botAI = GetBotAI(bot);
    if (!botAI)
        return "NO_AI";

    SpellInfo const* const spellInfo = sSpellMgr->GetSpellInfo(spellId);
    if (!spellInfo || !ProfessionRecipeRequiresExactItemTarget(spellInfo))
        return "NOT_ITEM_TARGET_RECIPE";

    if (bot->HasUnitState(UNIT_STATE_LOST_CONTROL))
        return "LOST_CONTROL";

    if (bot->IsFlying() || bot->HasUnitState(UNIT_STATE_IN_FLIGHT))
        return "IN_FLIGHT";

    if (bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL) != nullptr)
        return "CHANNELING";

    if (bot->GetSpellHistory()->HasCooldown(spellId, 0, true))
        return "NOT_READY";

    if (!bot->IsStandState())
    {
        bot->SetStandState(UNIT_STAND_STATE_STAND);
        return "NOT_STANDING";
    }

    uint32 const castTime = !spellInfo->IsChanneled() ? spellInfo->CalcCastTime(bot) : spellInfo->GetDuration();
    if ((castTime || spellInfo->IsAutoRepeatRangedSpell()) && bot->isMoving())
        return "MOVING";

    Spell spell(bot, spellInfo, TRIGGERED_NONE);
    SpellCastTargets targets;
    targets.SetItemTarget(targetItem);
    spell.InitExplicitTargets(targets);

    SpellCastResult const checkResult = spell.CheckCast(true);
    if (checkResult == SPELL_FAILED_BAD_TARGETS ||
        checkResult == SPELL_FAILED_ITEM_ENCHANT_TRADE_WINDOW ||
        checkResult == SPELL_FAILED_NOT_TRADEABLE ||
        checkResult == SPELL_FAILED_EQUIPPED_ITEM_CLASS)
    {
        return "INVALID_TARGET_ITEM";
    }
    if (checkResult != SPELL_CAST_OK)
        return GetSpellCastFailureReason(checkResult);

    return botAI->CastSpell(spellId, bot, targetItem) ? "OK" : "TRY_AGAIN";
}
// MB_CRAFT_RECIPE_TARGET_V1_HELPERS_END

void BuildProfessionRecipeCastTargets(Player* bot, PlayerbotAI* botAI, SpellInfo const* spellInfo, SpellCastTargets& targets)
{
    if (!bot || !spellInfo)
        return;

    if (spellInfo->Effects[0].Effect != SPELL_EFFECT_OPEN_LOCK &&
        (spellInfo->Targets & TARGET_FLAG_ITEM || spellInfo->Targets & TARGET_FLAG_GAMEOBJECT_ITEM))
    {
        Item* item = nullptr;
        if (botAI && botAI->GetAiObjectContext())
            item = botAI->GetAiObjectContext()->GetValue<Item*>("item for spell", spellInfo->Id)->Get();

        targets.SetItemTarget(item);
    }
    else if (spellInfo->Targets & TARGET_FLAG_DEST_LOCATION)
        targets.SetDst(*bot);
    else if (spellInfo->Targets & TARGET_FLAG_SOURCE_LOCATION)
        targets.SetDst(*bot);
    else
        targets.SetUnitTarget(bot);
}

std::string CheckProfessionRecipeCast(Player* bot, PlayerbotAI* botAI, SpellInfo const* spellInfo)
{
    if (!bot || !spellInfo)
        return "BAD_RECIPE";

    Spell* const spell = new Spell(bot, spellInfo, TRIGGERED_NONE);
    SpellCastTargets targets;
    BuildProfessionRecipeCastTargets(bot, botAI, spellInfo, targets);

    SpellCastResult const result = spell->CheckCast(true);
    delete spell;

    return GetSpellCastFailureReason(result);
}

std::string CastProfessionRecipe(Player* bot, uint32 spellId)
{
    if (!bot || !spellId)
        return "BAD_REQUEST";

    PlayerbotAI* const botAI = GetBotAI(bot);
    if (!botAI)
        return "NO_AI";

    SpellInfo const* const spellInfo = sSpellMgr->GetSpellInfo(spellId);
    if (!spellInfo)
        return "BAD_RECIPE";

    if (bot->HasUnitState(UNIT_STATE_LOST_CONTROL))
        return "LOST_CONTROL";

    if (bot->IsFlying() || bot->HasUnitState(UNIT_STATE_IN_FLIGHT))
        return "IN_FLIGHT";

    if (bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL) != nullptr)
        return "CHANNELING";

    if (bot->GetSpellHistory()->HasCooldown(spellId, 0, true))
        return "NOT_READY";

    if (!bot->IsStandState())
    {
        bot->SetStandState(UNIT_STAND_STATE_STAND);
        return "NOT_STANDING";
    }

    uint32 const castTime = !spellInfo->IsChanneled() ? spellInfo->CalcCastTime(bot) : spellInfo->GetDuration();
    if ((castTime || spellInfo->IsAutoRepeatRangedSpell()) && bot->isMoving())
        return "MOVING";

    std::string const checkResult = CheckProfessionRecipeCast(bot, botAI, spellInfo);
    if (checkResult != "OK")
        return checkResult;

    return botAI->CastSpell(spellId, bot) ? "OK" : "TRY_AGAIN";
}

std::vector<ProfessionRecipeEntryData> BuildProfessionRecipeEntries(Player* bot, uint32 skillId)
{
    std::vector<ProfessionRecipeEntryData> entries;
    if (!bot || !skillId)
        return entries;

    std::set<std::string> seenNames;
    std::map<uint32, uint32> const itemCounts = BuildBotInventoryItemCounts(bot);

    for (PlayerSpellMap::const_iterator it = bot->GetSpellMap().begin(); it != bot->GetSpellMap().end(); ++it)
    {
        if (!it->second)
            continue;

        if (it->second->State == PLAYERSPELL_REMOVED || !it->second->Active)
            continue;

        if (!(it->second->specMask & bot->GetActiveSpecMask()))
            continue;

        SkillLineAbilityEntry const* const skillLine = GetSkillLineAbilityForSpell(it->first);
        if (!skillLine || skillLine->SkillLine != skillId)
            continue;

        SpellInfo const* const spellInfo = sSpellMgr->GetSpellInfo(it->first);
        if (!spellInfo || spellInfo->IsPassive() || !spellInfo->SpellName[0])
            continue;

        std::string const spellName = spellInfo->SpellName[0];
        if (spellName.empty() || !seenNames.insert(spellName).second)
            continue;

        ProfessionRecipeEntryData entry;
        entry.spellId = it->first;
        entry.spellName = spellName;
        entry.difficulty = GetRecipeDifficulty(bot, skillLine);
        entry.materials = BuildRecipeMaterialsPayload(spellInfo, itemCounts, entry.craftable);
        if (entry.craftable && !BotHasRecipeRequiredTools(bot, spellInfo))
            entry.craftable = 0;

        entry.itemId = GetRecipeCreatedItemId(spellInfo);

        entries.push_back(entry);
    }

    std::sort(entries.begin(), entries.end(), [](ProfessionRecipeEntryData const& left, ProfessionRecipeEntryData const& right)
    {
        if (left.difficulty != right.difficulty)
            return left.difficulty < right.difficulty;
        if (left.spellName != right.spellName)
            return left.spellName < right.spellName;
        return left.spellId < right.spellId;
    });

    return entries;
}

struct EnchantTradeMaterialData
{
    uint32 itemId = 0;
    uint32 required = 0;
    uint32 available = 0;
};

struct EnchantTradeEntryData
{
    uint32 spellId = 0;
    std::string spellName;
    std::string difficulty;
    uint32 available = 0;
    uint32 hasTools = 0;
    std::vector<EnchantTradeMaterialData> materials;
};

bool IsEnchantTradeSpell(SpellInfo const* spellInfo)
{
    if (!spellInfo || spellInfo->IsPassive())
        return false;

    for (uint32 effectIndex = 0; effectIndex < MAX_SPELL_EFFECTS; ++effectIndex)
    {
        if (spellInfo->Effects[effectIndex].Effect != SPELL_EFFECT_ENCHANT_ITEM)
            continue;

        SpellItemEnchantmentEntry const* const enchantEntry =
            sSpellItemEnchantmentStore.LookupEntry(spellInfo->Effects[effectIndex].MiscValue);
        if (enchantEntry && !(enchantEntry->slot & ENCHANTMENT_CAN_SOULBOUND))
            return true;
    }

    return false;
}

void BuildEnchantTradeMaterials(SpellInfo const* spellInfo, std::map<uint32, uint32> const& itemCounts,
    std::vector<EnchantTradeMaterialData>& materials, uint32& available)
{
    materials.clear();
    available = spellInfo ? 1 : 0;
    if (!spellInfo)
        return;

    for (uint32 index = 0; index < MAX_SPELL_REAGENTS; ++index)
    {
        if (spellInfo->Reagent[index] <= 0 || spellInfo->ReagentCount[index] <= 0)
            continue;

        EnchantTradeMaterialData material;
        material.itemId = static_cast<uint32>(spellInfo->Reagent[index]);
        material.required = spellInfo->ReagentCount[index];
        material.available = itemCounts.count(material.itemId) ? itemCounts.at(material.itemId) : 0;
        if (material.available < material.required)
            available = 0;
        materials.push_back(material);
    }
}

std::string ValidateEnchantTradeSpellIdentity(Player* bot, uint32 spellId, SpellInfo const*& spellInfo)
{
    spellInfo = nullptr;
    if (!bot || !spellId)
        return "BAD_REQUEST";

    if (!bot->HasSkill(SKILL_ENCHANTING))
        return "NOT_ENCHANTER";

    if (!IsKnownActiveBotSpell(bot, spellId))
        return "UNKNOWN_ENCHANT";

    SkillLineAbilityEntry const* const skillLine = GetSkillLineAbilityForSpell(spellId);
    if (!skillLine || skillLine->SkillLine != SKILL_ENCHANTING)
        return "BAD_ENCHANT";

    spellInfo = sSpellMgr->GetSpellInfo(spellId);
    if (!IsEnchantTradeSpell(spellInfo))
        return "BAD_ENCHANT";

    return "OK";
}

std::vector<EnchantTradeEntryData> BuildEnchantTradeEntries(Player* bot)
{
    std::vector<EnchantTradeEntryData> entries;
    if (!bot || !bot->HasSkill(SKILL_ENCHANTING))
        return entries;

    std::map<uint32, uint32> const itemCounts = BuildBotInventoryItemCounts(bot);
    for (PlayerSpellMap::const_iterator it = bot->GetSpellMap().begin(); it != bot->GetSpellMap().end(); ++it)
    {
        SpellInfo const* spellInfo = nullptr;
        if (ValidateEnchantTradeSpellIdentity(bot, it->first, spellInfo) != "OK" || !spellInfo || !spellInfo->SpellName[0])
            continue;

        SkillLineAbilityEntry const* const skillLine = GetSkillLineAbilityForSpell(it->first);
        if (!skillLine)
            continue;

        EnchantTradeEntryData entry;
        entry.spellId = it->first;
        entry.spellName = spellInfo->SpellName[0];
        entry.difficulty = GetRecipeDifficulty(bot, skillLine);
        BuildEnchantTradeMaterials(spellInfo, itemCounts, entry.materials, entry.available);
        entry.hasTools = BotHasRecipeRequiredTools(bot, spellInfo) ? 1 : 0;
        if (!entry.hasTools)
            entry.available = 0;
        entries.push_back(entry);
    }

    std::sort(entries.begin(), entries.end(), [](EnchantTradeEntryData const& left, EnchantTradeEntryData const& right)
    {
        if (left.spellName != right.spellName)
            return left.spellName < right.spellName;
        return left.spellId < right.spellId;
    });

    if (entries.size() > kMaxEnchantTradeEntries)
        entries.resize(kMaxEnchantTradeEntries);

    return entries;
}

InventorySummaryData BuildInventorySummary(Player* bot)
{
    InventorySummaryData summary;
    if (!bot)
        return summary;

    uint32 const money = bot->GetMoney();
    summary.gold = money / 10000;
    summary.silver = (money % 10000) / 100;
    summary.copper = money % 100;

    uint32 used = 0;
    uint32 total = 16;

    for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
    {
        if (bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
            ++used;
    }

    for (uint8 bag = INVENTORY_SLOT_BAG_START; bag < INVENTORY_SLOT_BAG_END; ++bag)
    {
        if (Bag const* const pBag = (Bag*)bot->GetItemByPos(INVENTORY_SLOT_BAG_0, bag))
        {
            ItemTemplate const* const proto = pBag->GetTemplate();
            if (proto && proto->Class == ITEM_CLASS_CONTAINER && proto->SubClass == ITEM_SUBCLASS_CONTAINER)
            {
                total += pBag->GetBagSize();
                used += pBag->GetBagSize() - pBag->GetFreeSlots();
            }
        }
    }

    summary.bagUsed = used;
    summary.bagTotal = total;
    return summary;
}

uint32 BuildDurabilityPct(Player* bot)
{
    if (!bot)
        return 0;

    uint32 current = 0;
    uint32 maximum = 0;

    for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
    {
        Item* const item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
        if (!item)
            continue;

        uint32 const itemMax = item->GetUInt32Value(ITEM_FIELD_MAXDURABILITY);
        if (!itemMax)
            continue;

        uint32 const itemCurrent = item->GetUInt32Value(ITEM_FIELD_DURABILITY);
        maximum += itemMax;
        current += std::min(itemCurrent, itemMax);
    }

    if (!maximum)
        return 100;

    return std::min<uint32>(100, (current * 100u) / maximum);
}

uint32 BuildXpPct(Player* bot)
{
    if (!bot)
        return 0;

    uint32 const nextLevelXp = bot->GetUInt32Value(PLAYER_NEXT_LEVEL_XP);
    if (!nextLevelXp)
        return 0;

    return std::min<uint32>(100, (bot->GetUInt32Value(PLAYER_XP) * 100u) / nextLevelXp);
}

StatsData BuildStatsData(Player* bot)
{
    StatsData data;
    if (!bot)
        return data;

    data.name = bot->GetName();
    data.level = bot->GetLevel();

    uint32 const money = bot->GetMoney();
    data.gold = money / 10000;
    data.silver = (money % 10000) / 100;
    data.copper = money % 100;

    InventorySummaryData const inventory = BuildInventorySummary(bot);
    data.bagUsed = inventory.bagUsed;
    data.bagTotal = inventory.bagTotal;
    data.durabilityPct = BuildDurabilityPct(bot);
    data.xpPct = BuildXpPct(bot);
    data.manaPct = GetPct(bot->GetPower(POWER_MANA), bot->GetMaxPower(POWER_MANA));

    return data;
}

std::string BuildStatsPayload(Player* bot)
{
    StatsData const data = BuildStatsData(bot);
    if (data.name.empty())
        return "";

    std::ostringstream out;
    out << UrlEncodeField(data.name)
        << kFieldSeparator << data.level
        << kFieldSeparator << data.gold
        << kFieldSeparator << data.silver
        << kFieldSeparator << data.copper
        << kFieldSeparator << data.bagUsed
        << kFieldSeparator << data.bagTotal
        << kFieldSeparator << data.durabilityPct
        << kFieldSeparator << data.xpPct
        << kFieldSeparator << data.manaPct;

    return out.str();
}

Player* FindAuthorizedLocalInventoryBot(Player* requester, std::string const& botName)
{
    if (!requester || !requester->GetSession() || !requester->IsInWorld() ||
        requester->IsBeingTeleported())
        return nullptr;

    Player* const bot = FindLocalVisibleEquipmentBot(requester, botName);
    if (!bot || !bot->GetSession() || !bot->IsInWorld() || bot->IsBeingTeleported() ||
        bot->GetMap() != requester->GetMap())
        return nullptr;

    PlayerbotAI* const botAI = GetBotAI(bot);
    if (!botAI || !botAI->GetSecurity() ||
        !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
        return nullptr;

    return bot;
}

void SendInventorySnapshot(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& requestToken)
{
    std::string const trimmedBotName = Trim(botName);
    Player* const bot = FindAuthorizedLocalInventoryBot(requester, trimmedBotName);

    std::string const prefixPayload = trimmedBotName + std::string(1, kFieldSeparator) + requestToken;
    SendAddonPacket(requester, replyType, "INV_BEGIN", prefixPayload);

    if (!bot)
    {
        SendAddonPacket(requester, replyType, "INV_END", prefixPayload);
        return;
    }

    InventorySummaryData const summary = BuildInventorySummary(bot);
    std::ostringstream summaryPayload;
    summaryPayload << bot->GetName() << kFieldSeparator << requestToken << kFieldSeparator << summary.gold << kFieldSeparator
                   << summary.silver << kFieldSeparator << summary.copper << kFieldSeparator << summary.bagUsed
                   << kFieldSeparator << summary.bagTotal;
    SendAddonPacket(requester, replyType, "INV_SUMMARY", summaryPayload.str());

    PlayerbotAI* const botAI = sPlayerbotsMgr.GetPlayerbotAI(bot);
    if (botAI)
    {
        std::map<uint32, uint32> itemCounts;
        std::map<uint32, ItemTemplate const*> itemTemplates;
        std::map<uint32, bool> soulboundByEntry;

        std::vector<Item*> const items = botAI->GetInventoryItems();
        for (Item* const item : items)
        {
            if (!item)
                continue;

            ItemTemplate const* const proto = item->GetTemplate();
            if (!proto)
                continue;

            uint32 const itemId = proto->ItemId;
            itemCounts[itemId] += item->GetCount();
            itemTemplates[itemId] = proto;
            if (item->IsSoulBound())
                soulboundByEntry[itemId] = true;
        }

        for (auto const& entry : itemCounts)
        {
            ItemTemplate const* const proto = itemTemplates[entry.first];
            if (!proto)
                continue;

            std::string line = ChatHelper::FormatItem(proto, entry.second);
            if (soulboundByEntry[entry.first])
                line += " (soulbound)";

            std::string payload = bot->GetName();
            payload += kFieldSeparator;
            payload += requestToken;
            payload += kFieldSeparator;
            payload += UrlEncodeField(line);
            SendAddonPacket(requester, replyType, "INV_ITEM", payload);
        }
    }

    SendAddonPacket(requester, replyType, "INV_END", bot->GetName() + std::string(1, kFieldSeparator) + requestToken);
}

struct InventoryExactRateState
{
    std::deque<std::chrono::steady_clock::time_point> requests;
};

std::map<std::string, InventoryExactRateState> sInventoryExactRateStates;

bool ConsumeInventoryExactRateLimit(Player* requester)
{
    if (!requester)
        return false;

    std::chrono::steady_clock::time_point const now = std::chrono::steady_clock::now();
    std::string const key = requester->GetName();
    InventoryExactRateState& state = sInventoryExactRateStates[key];

    while (!state.requests.empty() && now - state.requests.front() >= kInventoryExactRateWindow)
        state.requests.pop_front();

    if (state.requests.size() >= kInventoryExactRateLimit)
        return false;

    state.requests.push_back(now);

    if (sInventoryExactRateStates.size() > 512)
    {
        for (auto it = sInventoryExactRateStates.begin(); it != sInventoryExactRateStates.end();)
        {
            while (!it->second.requests.empty() && now - it->second.requests.front() >= kInventoryExactRateWindow)
                it->second.requests.pop_front();

            if (it->second.requests.empty() && it->first != key)
                it = sInventoryExactRateStates.erase(it);
            else
                ++it;
        }
    }

    return true;
}

struct BankSnapshotRateState
{
    std::deque<std::chrono::steady_clock::time_point> requests;
};

std::map<std::string, BankSnapshotRateState> sBankSnapshotRateStates;

void PruneBankSnapshotRateState(BankSnapshotRateState& state, std::chrono::steady_clock::time_point const now)
{
    while (!state.requests.empty() && now - state.requests.front() >= kBankSnapshotRateWindow)
        state.requests.pop_front();
}

bool ConsumeBankSnapshotRateLimit(Player* requester)
{
    if (!requester)
        return false;

    std::chrono::steady_clock::time_point const now = std::chrono::steady_clock::now();
    std::string const key = requester->GetName();
    auto stateIt = sBankSnapshotRateStates.find(key);

    if (stateIt == sBankSnapshotRateStates.end())
    {
        if (sBankSnapshotRateStates.size() >= kBankSnapshotMaxRequesterStates)
        {
            for (auto it = sBankSnapshotRateStates.begin(); it != sBankSnapshotRateStates.end();)
            {
                PruneBankSnapshotRateState(it->second, now);
                if (it->second.requests.empty())
                    it = sBankSnapshotRateStates.erase(it);
                else
                    ++it;
            }
        }

        if (sBankSnapshotRateStates.size() >= kBankSnapshotMaxRequesterStates)
            return false;

        stateIt = sBankSnapshotRateStates.emplace(key, BankSnapshotRateState()).first;
    }

    BankSnapshotRateState& state = stateIt->second;
    PruneBankSnapshotRateState(state, now);

    if (state.requests.size() >= kBankSnapshotRateLimit)
        return false;

    state.requests.push_back(now);
    return true;
}

struct InventoryItemMoveRequestState
{
    std::deque<std::chrono::steady_clock::time_point> requests;
    std::deque<std::pair<std::string, std::chrono::steady_clock::time_point>> recentTokens;
};

struct InventoryItemMovePositionState
{
    bool present;
    uint64 guidCounter;
    uint32 itemId;
    uint32 count;
};

std::map<std::string, InventoryItemMoveRequestState> sInventoryItemMoveRequestStates;

void PruneInventoryItemMoveRequestState(InventoryItemMoveRequestState& state, std::chrono::steady_clock::time_point const now)
{
    while (!state.requests.empty() && now - state.requests.front() >= kInventoryItemMoveRateWindow)
        state.requests.pop_front();
    while (!state.recentTokens.empty() && now - state.recentTokens.front().second >= kInventoryItemMoveReplayTtl)
        state.recentTokens.pop_front();
    while (state.recentTokens.size() > kInventoryItemMoveMaxRecentTokens)
        state.recentTokens.pop_front();
}

bool ConsumeInventoryItemMoveRateLimit(Player* requester)
{
    if (!requester)
        return false;

    std::chrono::steady_clock::time_point const now = std::chrono::steady_clock::now();
    std::string const key = requester->GetName();
    auto stateIt = sInventoryItemMoveRequestStates.find(key);

    if (stateIt == sInventoryItemMoveRequestStates.end())
    {
        if (sInventoryItemMoveRequestStates.size() >= kInventoryItemMoveMaxRequesterStates)
        {
            for (auto it = sInventoryItemMoveRequestStates.begin(); it != sInventoryItemMoveRequestStates.end();)
            {
                PruneInventoryItemMoveRequestState(it->second, now);
                if (it->second.requests.empty() && it->second.recentTokens.empty())
                    it = sInventoryItemMoveRequestStates.erase(it);
                else
                    ++it;
            }
        }

        if (sInventoryItemMoveRequestStates.size() >= kInventoryItemMoveMaxRequesterStates)
            return false;

        stateIt = sInventoryItemMoveRequestStates.emplace(key, InventoryItemMoveRequestState()).first;
    }

    InventoryItemMoveRequestState& state = stateIt->second;
    PruneInventoryItemMoveRequestState(state, now);

    if (state.requests.size() >= kInventoryItemMoveRateLimit)
        return false;

    state.requests.push_back(now);
    return true;
}

bool RegisterInventoryItemMoveToken(Player* requester, std::string const& token)
{
    if (!requester || token.empty())
        return false;

    std::chrono::steady_clock::time_point const now = std::chrono::steady_clock::now();
    auto stateIt = sInventoryItemMoveRequestStates.find(requester->GetName());
    if (stateIt == sInventoryItemMoveRequestStates.end())
        return false;

    InventoryItemMoveRequestState& state = stateIt->second;
    PruneInventoryItemMoveRequestState(state, now);

    for (auto const& entry : state.recentTokens)
    {
        if (entry.first == token)
            return false;
    }

    state.recentTokens.push_back(std::make_pair(token, now));
    while (state.recentTokens.size() > kInventoryItemMoveMaxRecentTokens)
        state.recentTokens.pop_front();
    return true;
}

struct InventoryItemDepositExactRequestState
{
    std::deque<std::chrono::steady_clock::time_point> requests;
    std::deque<std::pair<std::string, std::chrono::steady_clock::time_point>> recentTokens;
};

std::map<std::string, InventoryItemDepositExactRequestState> sInventoryItemDepositExactRequestStates;

void PruneInventoryItemDepositExactRequestState(
    InventoryItemDepositExactRequestState& state,
    std::chrono::steady_clock::time_point const now)
{
    while (!state.requests.empty() && now - state.requests.front() >= kInventoryItemDepositExactRateWindow)
        state.requests.pop_front();
    while (!state.recentTokens.empty() && now - state.recentTokens.front().second >= kInventoryItemDepositExactReplayTtl)
        state.recentTokens.pop_front();
    while (state.recentTokens.size() > kInventoryItemDepositExactMaxRecentTokens)
        state.recentTokens.pop_front();
}

bool ConsumeInventoryItemDepositExactRateLimit(Player* requester)
{
    if (!requester)
        return false;

    std::chrono::steady_clock::time_point const now = std::chrono::steady_clock::now();
    std::string const key = requester->GetName();
    auto stateIt = sInventoryItemDepositExactRequestStates.find(key);

    if (stateIt == sInventoryItemDepositExactRequestStates.end())
    {
        if (sInventoryItemDepositExactRequestStates.size() >= kInventoryItemDepositExactMaxRequesterStates)
        {
            for (auto it = sInventoryItemDepositExactRequestStates.begin();
                 it != sInventoryItemDepositExactRequestStates.end();)
            {
                PruneInventoryItemDepositExactRequestState(it->second, now);
                if (it->second.requests.empty() && it->second.recentTokens.empty())
                    it = sInventoryItemDepositExactRequestStates.erase(it);
                else
                    ++it;
            }
        }

        if (sInventoryItemDepositExactRequestStates.size() >= kInventoryItemDepositExactMaxRequesterStates)
            return false;

        stateIt = sInventoryItemDepositExactRequestStates.emplace(
            key, InventoryItemDepositExactRequestState()).first;
    }

    InventoryItemDepositExactRequestState& state = stateIt->second;
    PruneInventoryItemDepositExactRequestState(state, now);

    if (state.requests.size() >= kInventoryItemDepositExactRateLimit)
        return false;

    state.requests.push_back(now);
    return true;
}

bool RegisterInventoryItemDepositExactToken(Player* requester, std::string const& token)
{
    if (!requester || !IsValidRequestToken(token))
        return false;

    std::chrono::steady_clock::time_point const now = std::chrono::steady_clock::now();
    auto stateIt = sInventoryItemDepositExactRequestStates.find(requester->GetName());
    if (stateIt == sInventoryItemDepositExactRequestStates.end())
        return false;

    InventoryItemDepositExactRequestState& state = stateIt->second;
    PruneInventoryItemDepositExactRequestState(state, now);

    for (auto const& entry : state.recentTokens)
        if (entry.first == token)
            return false;

    state.recentTokens.push_back(std::make_pair(token, now));
    while (state.recentTokens.size() > kInventoryItemDepositExactMaxRecentTokens)
        state.recentTokens.pop_front();

    return true;
}

// MB_LOOT_RULE_ITEM_V1_RATE_BEGIN
struct LootRuleItemRequestState
{
    std::deque<std::chrono::steady_clock::time_point> requests;
    std::deque<std::pair<std::string, std::chrono::steady_clock::time_point>> recentTokens;
};

std::map<std::string, LootRuleItemRequestState> sLootRuleItemRequestStates;

void PruneLootRuleItemRequestState(
    LootRuleItemRequestState& state,
    std::chrono::steady_clock::time_point const now)
{
    while (!state.requests.empty() && now - state.requests.front() >= kLootRuleItemRateWindow)
        state.requests.pop_front();
    while (!state.recentTokens.empty() && now - state.recentTokens.front().second >= kLootRuleItemReplayTtl)
        state.recentTokens.pop_front();
    while (state.recentTokens.size() > kLootRuleItemMaxRecentTokens)
        state.recentTokens.pop_front();
}

bool ConsumeLootRuleItemRateLimit(Player* requester)
{
    if (!requester)
        return false;

    std::chrono::steady_clock::time_point const now = std::chrono::steady_clock::now();
    std::string const key = requester->GetName();
    auto stateIt = sLootRuleItemRequestStates.find(key);
    if (stateIt == sLootRuleItemRequestStates.end())
    {
        if (sLootRuleItemRequestStates.size() >= kLootRuleItemMaxRequesterStates)
        {
            for (auto it = sLootRuleItemRequestStates.begin(); it != sLootRuleItemRequestStates.end();)
            {
                PruneLootRuleItemRequestState(it->second, now);
                if (it->second.requests.empty() && it->second.recentTokens.empty())
                    it = sLootRuleItemRequestStates.erase(it);
                else
                    ++it;
            }
        }

        if (sLootRuleItemRequestStates.size() >= kLootRuleItemMaxRequesterStates)
            return false;

        stateIt = sLootRuleItemRequestStates.emplace(key, LootRuleItemRequestState()).first;
    }

    LootRuleItemRequestState& state = stateIt->second;
    PruneLootRuleItemRequestState(state, now);
    if (state.requests.size() >= kLootRuleItemRateLimit)
        return false;

    state.requests.push_back(now);
    return true;
}

bool RegisterLootRuleItemToken(Player* requester, std::string const& token)
{
    if (!requester || !IsValidRequestToken(token))
        return false;

    std::chrono::steady_clock::time_point const now = std::chrono::steady_clock::now();
    auto stateIt = sLootRuleItemRequestStates.find(requester->GetName());
    if (stateIt == sLootRuleItemRequestStates.end())
        return false;

    LootRuleItemRequestState& state = stateIt->second;
    PruneLootRuleItemRequestState(state, now);
    for (auto const& entry : state.recentTokens)
        if (entry.first == token)
            return false;

    state.recentTokens.push_back(std::make_pair(token, now));
    while (state.recentTokens.size() > kLootRuleItemMaxRecentTokens)
        state.recentTokens.pop_front();
    return true;
}
// MB_LOOT_RULE_ITEM_PERSISTENCE_BUDGET_BEGIN
std::deque<std::chrono::steady_clock::time_point> sLootRuleItemPersistenceSaves;

bool ReserveLootRuleItemPersistenceBudget(std::size_t count)
{
    if (count == 0)
        return true;
    if (count > kLootRuleItemPersistenceBudget)
        return false;

    std::chrono::steady_clock::time_point const now = std::chrono::steady_clock::now();
    while (!sLootRuleItemPersistenceSaves.empty() &&
           now - sLootRuleItemPersistenceSaves.front() >= kLootRuleItemPersistenceWindow)
    {
        sLootRuleItemPersistenceSaves.pop_front();
    }

    if (sLootRuleItemPersistenceSaves.size() > kLootRuleItemPersistenceBudget - count)
        return false;

    for (std::size_t i = 0; i < count; ++i)
        sLootRuleItemPersistenceSaves.push_back(now);

    return true;
}
// MB_LOOT_RULE_ITEM_PERSISTENCE_BUDGET_END
// MB_LOOT_RULE_ITEM_V1_RATE_END
struct InventoryItemTradeRequestState
{
    std::deque<std::chrono::steady_clock::time_point> requests;
    std::deque<std::pair<std::string, std::chrono::steady_clock::time_point>> recentTokens;
};

std::map<std::string, InventoryItemTradeRequestState> sInventoryItemTradeRequestStates;

void PruneInventoryItemTradeRequestState(InventoryItemTradeRequestState& state, std::chrono::steady_clock::time_point const now)
{
    while (!state.requests.empty() && now - state.requests.front() >= kInventoryItemTradeRateWindow)
        state.requests.pop_front();
    while (!state.recentTokens.empty() && now - state.recentTokens.front().second >= kInventoryItemTradeReplayTtl)
        state.recentTokens.pop_front();
    while (state.recentTokens.size() > kInventoryItemTradeMaxRecentTokens)
        state.recentTokens.pop_front();
}

bool ConsumeInventoryItemTradeRateLimit(Player* requester)
{
    if (!requester)
        return false;

    std::chrono::steady_clock::time_point const now = std::chrono::steady_clock::now();
    std::string const key = requester->GetName();
    auto stateIt = sInventoryItemTradeRequestStates.find(key);

    if (stateIt == sInventoryItemTradeRequestStates.end())
    {
        if (sInventoryItemTradeRequestStates.size() >= kInventoryItemTradeMaxRequesterStates)
        {
            for (auto it = sInventoryItemTradeRequestStates.begin(); it != sInventoryItemTradeRequestStates.end();)
            {
                PruneInventoryItemTradeRequestState(it->second, now);
                if (it->second.requests.empty() && it->second.recentTokens.empty())
                    it = sInventoryItemTradeRequestStates.erase(it);
                else
                    ++it;
            }
        }

        if (sInventoryItemTradeRequestStates.size() >= kInventoryItemTradeMaxRequesterStates)
            return false;

        stateIt = sInventoryItemTradeRequestStates.emplace(key, InventoryItemTradeRequestState()).first;
    }

    InventoryItemTradeRequestState& state = stateIt->second;
    PruneInventoryItemTradeRequestState(state, now);

    if (state.requests.size() >= kInventoryItemTradeRateLimit)
        return false;

    state.requests.push_back(now);
    return true;
}

bool RegisterInventoryItemTradeToken(Player* requester, std::string const& token)
{
    if (!requester || token.empty())
        return false;

    std::chrono::steady_clock::time_point const now = std::chrono::steady_clock::now();
    auto stateIt = sInventoryItemTradeRequestStates.find(requester->GetName());
    if (stateIt == sInventoryItemTradeRequestStates.end())
        return false;

    InventoryItemTradeRequestState& state = stateIt->second;
    PruneInventoryItemTradeRequestState(state, now);

    for (auto const& entry : state.recentTokens)
    {
        if (entry.first == token)
            return false;
    }

    state.recentTokens.push_back(std::make_pair(token, now));
    while (state.recentTokens.size() > kInventoryItemTradeMaxRecentTokens)
        state.recentTokens.pop_front();
    return true;
}

struct InventoryItemEquipRequestState
{
    std::deque<std::chrono::steady_clock::time_point> requests;
    std::deque<std::pair<std::string, std::chrono::steady_clock::time_point>> recentTokens;
};

std::map<std::string, InventoryItemEquipRequestState> sInventoryItemEquipRequestStates;

void PruneInventoryItemEquipRequestState(InventoryItemEquipRequestState& state, std::chrono::steady_clock::time_point const now)
{
    while (!state.requests.empty() && now - state.requests.front() >= kInventoryItemEquipRateWindow)
        state.requests.pop_front();
    while (!state.recentTokens.empty() && now - state.recentTokens.front().second >= kInventoryItemEquipReplayTtl)
        state.recentTokens.pop_front();
    while (state.recentTokens.size() > kInventoryItemEquipMaxRecentTokens)
        state.recentTokens.pop_front();
}

bool ConsumeInventoryItemEquipRateLimit(Player* requester)
{
    if (!requester)
        return false;

    std::chrono::steady_clock::time_point const now = std::chrono::steady_clock::now();
    std::string const key = requester->GetName();
    auto stateIt = sInventoryItemEquipRequestStates.find(key);

    if (stateIt == sInventoryItemEquipRequestStates.end())
    {
        if (sInventoryItemEquipRequestStates.size() >= kInventoryItemEquipMaxRequesterStates)
        {
            for (auto it = sInventoryItemEquipRequestStates.begin(); it != sInventoryItemEquipRequestStates.end();)
            {
                PruneInventoryItemEquipRequestState(it->second, now);
                if (it->second.requests.empty() && it->second.recentTokens.empty())
                    it = sInventoryItemEquipRequestStates.erase(it);
                else
                    ++it;
            }
        }

        if (sInventoryItemEquipRequestStates.size() >= kInventoryItemEquipMaxRequesterStates)
            return false;

        stateIt = sInventoryItemEquipRequestStates.emplace(key, InventoryItemEquipRequestState()).first;
    }

    InventoryItemEquipRequestState& state = stateIt->second;
    PruneInventoryItemEquipRequestState(state, now);

    if (state.requests.size() >= kInventoryItemEquipRateLimit)
        return false;

    state.requests.push_back(now);
    return true;
}

bool RegisterInventoryItemEquipToken(Player* requester, std::string const& token)
{
    if (!requester || token.empty())
        return false;

    std::chrono::steady_clock::time_point const now = std::chrono::steady_clock::now();
    auto stateIt = sInventoryItemEquipRequestStates.find(requester->GetName());
    if (stateIt == sInventoryItemEquipRequestStates.end())
        return false;

    InventoryItemEquipRequestState& state = stateIt->second;
    PruneInventoryItemEquipRequestState(state, now);

    for (auto const& entry : state.recentTokens)
    {
        if (entry.first == token)
            return false;
    }

    state.recentTokens.push_back(std::make_pair(token, now));
    while (state.recentTokens.size() > kInventoryItemEquipMaxRecentTokens)
        state.recentTokens.pop_front();
    return true;
}

struct InventoryItemUnequipRequestState
{
    std::deque<std::chrono::steady_clock::time_point> requests;
    std::deque<std::pair<std::string, std::chrono::steady_clock::time_point>> recentTokens;
};

std::map<std::string, InventoryItemUnequipRequestState> sInventoryItemUnequipRequestStates;

void PruneInventoryItemUnequipRequestState(InventoryItemUnequipRequestState& state, std::chrono::steady_clock::time_point const now)
{
    while (!state.requests.empty() && now - state.requests.front() >= kInventoryItemUnequipRateWindow)
        state.requests.pop_front();
    while (!state.recentTokens.empty() && now - state.recentTokens.front().second >= kInventoryItemUnequipReplayTtl)
        state.recentTokens.pop_front();
    while (state.recentTokens.size() > kInventoryItemUnequipMaxRecentTokens)
        state.recentTokens.pop_front();
}

bool ConsumeInventoryItemUnequipRateLimit(Player* requester)
{
    if (!requester)
        return false;

    std::chrono::steady_clock::time_point const now = std::chrono::steady_clock::now();
    std::string const key = requester->GetName();
    auto stateIt = sInventoryItemUnequipRequestStates.find(key);

    if (stateIt == sInventoryItemUnequipRequestStates.end())
    {
        if (sInventoryItemUnequipRequestStates.size() >= kInventoryItemUnequipMaxRequesterStates)
        {
            for (auto it = sInventoryItemUnequipRequestStates.begin(); it != sInventoryItemUnequipRequestStates.end();)
            {
                PruneInventoryItemUnequipRequestState(it->second, now);
                if (it->second.requests.empty() && it->second.recentTokens.empty())
                    it = sInventoryItemUnequipRequestStates.erase(it);
                else
                    ++it;
            }
        }

        if (sInventoryItemUnequipRequestStates.size() >= kInventoryItemUnequipMaxRequesterStates)
            return false;

        stateIt = sInventoryItemUnequipRequestStates.emplace(key, InventoryItemUnequipRequestState()).first;
    }

    InventoryItemUnequipRequestState& state = stateIt->second;
    PruneInventoryItemUnequipRequestState(state, now);

    if (state.requests.size() >= kInventoryItemUnequipRateLimit)
        return false;

    state.requests.push_back(now);
    return true;
}

bool RegisterInventoryItemUnequipToken(Player* requester, std::string const& token)
{
    if (!requester || token.empty())
        return false;

    std::chrono::steady_clock::time_point const now = std::chrono::steady_clock::now();
    auto stateIt = sInventoryItemUnequipRequestStates.find(requester->GetName());
    if (stateIt == sInventoryItemUnequipRequestStates.end())
        return false;

    InventoryItemUnequipRequestState& state = stateIt->second;
    PruneInventoryItemUnequipRequestState(state, now);

    for (auto const& entry : state.recentTokens)
    {
        if (entry.first == token)
            return false;
    }

    state.recentTokens.push_back(std::make_pair(token, now));
    while (state.recentTokens.size() > kInventoryItemUnequipMaxRecentTokens)
        state.recentTokens.pop_front();
    return true;
}

// MB_ITEM_DESTROY_RATE_V1_BEGIN
struct InventoryItemDestroyRequestState
{
    std::deque<std::chrono::steady_clock::time_point> requests;
    std::deque<std::pair<std::string, std::chrono::steady_clock::time_point>> recentTokens;
};

std::map<std::string, InventoryItemDestroyRequestState> sInventoryItemDestroyRequestStates;

void PruneInventoryItemDestroyRequestState(InventoryItemDestroyRequestState& state, std::chrono::steady_clock::time_point const now)
{
    while (!state.requests.empty() && now - state.requests.front() >= kInventoryItemDestroyRateWindow)
        state.requests.pop_front();
    while (!state.recentTokens.empty() && now - state.recentTokens.front().second >= kInventoryItemDestroyReplayTtl)
        state.recentTokens.pop_front();
    while (state.recentTokens.size() > kInventoryItemDestroyMaxRecentTokens)
        state.recentTokens.pop_front();
}

bool ConsumeInventoryItemDestroyRateLimit(Player* requester)
{
    if (!requester)
        return false;

    std::chrono::steady_clock::time_point const now = std::chrono::steady_clock::now();
    std::string const key = requester->GetName();
    auto stateIt = sInventoryItemDestroyRequestStates.find(key);

    if (stateIt == sInventoryItemDestroyRequestStates.end())
    {
        if (sInventoryItemDestroyRequestStates.size() >= kInventoryItemDestroyMaxRequesterStates)
        {
            for (auto it = sInventoryItemDestroyRequestStates.begin(); it != sInventoryItemDestroyRequestStates.end();)
            {
                PruneInventoryItemDestroyRequestState(it->second, now);
                if (it->second.requests.empty() && it->second.recentTokens.empty())
                    it = sInventoryItemDestroyRequestStates.erase(it);
                else
                    ++it;
            }
        }

        if (sInventoryItemDestroyRequestStates.size() >= kInventoryItemDestroyMaxRequesterStates)
            return false;

        stateIt = sInventoryItemDestroyRequestStates.emplace(key, InventoryItemDestroyRequestState()).first;
    }

    InventoryItemDestroyRequestState& state = stateIt->second;
    PruneInventoryItemDestroyRequestState(state, now);

    if (state.requests.size() >= kInventoryItemDestroyRateLimit)
        return false;

    state.requests.push_back(now);
    return true;
}

bool RegisterInventoryItemDestroyToken(Player* requester, std::string const& token)
{
    if (!requester || token.empty())
        return false;

    std::chrono::steady_clock::time_point const now = std::chrono::steady_clock::now();
    auto stateIt = sInventoryItemDestroyRequestStates.find(requester->GetName());
    if (stateIt == sInventoryItemDestroyRequestStates.end())
        return false;

    InventoryItemDestroyRequestState& state = stateIt->second;
    PruneInventoryItemDestroyRequestState(state, now);

    for (auto const& entry : state.recentTokens)
    {
        if (entry.first == token)
            return false;
    }

    state.recentTokens.push_back(std::make_pair(token, now));
    while (state.recentTokens.size() > kInventoryItemDestroyMaxRecentTokens)
        state.recentTokens.pop_front();
    return true;
}
// MB_ITEM_DESTROY_RATE_V1_END
// MB_ITEM_USE_RATE_V1_BEGIN
struct InventoryItemUseRequestState
{
    std::deque<std::chrono::steady_clock::time_point> requests;
    std::deque<std::pair<std::string, std::chrono::steady_clock::time_point>> recentTokens;
};

std::map<std::string, InventoryItemUseRequestState> sInventoryItemUseRequestStates;

void PruneInventoryItemUseRequestState(InventoryItemUseRequestState& state, std::chrono::steady_clock::time_point const now)
{
    while (!state.requests.empty() && now - state.requests.front() >= kInventoryItemUseRateWindow)
        state.requests.pop_front();
    while (!state.recentTokens.empty() && now - state.recentTokens.front().second >= kInventoryItemUseReplayTtl)
        state.recentTokens.pop_front();
    while (state.recentTokens.size() > kInventoryItemUseMaxRecentTokens)
        state.recentTokens.pop_front();
}

bool ConsumeInventoryItemUseRateLimit(Player* requester)
{
    if (!requester)
        return false;

    std::chrono::steady_clock::time_point const now = std::chrono::steady_clock::now();
    std::string const key = requester->GetName();
    auto stateIt = sInventoryItemUseRequestStates.find(key);

    if (stateIt == sInventoryItemUseRequestStates.end())
    {
        if (sInventoryItemUseRequestStates.size() >= kInventoryItemUseMaxRequesterStates)
        {
            for (auto it = sInventoryItemUseRequestStates.begin(); it != sInventoryItemUseRequestStates.end();)
            {
                PruneInventoryItemUseRequestState(it->second, now);
                if (it->second.requests.empty() && it->second.recentTokens.empty())
                    it = sInventoryItemUseRequestStates.erase(it);
                else
                    ++it;
            }
        }

        if (sInventoryItemUseRequestStates.size() >= kInventoryItemUseMaxRequesterStates)
            return false;

        stateIt = sInventoryItemUseRequestStates.emplace(key, InventoryItemUseRequestState()).first;
    }

    InventoryItemUseRequestState& state = stateIt->second;
    PruneInventoryItemUseRequestState(state, now);

    if (state.requests.size() >= kInventoryItemUseRateLimit)
        return false;

    state.requests.push_back(now);
    return true;
}

bool RegisterInventoryItemUseToken(Player* requester, std::string const& token)
{
    if (!requester || token.empty())
        return false;

    std::chrono::steady_clock::time_point const now = std::chrono::steady_clock::now();
    auto stateIt = sInventoryItemUseRequestStates.find(requester->GetName());
    if (stateIt == sInventoryItemUseRequestStates.end())
        return false;

    InventoryItemUseRequestState& state = stateIt->second;
    PruneInventoryItemUseRequestState(state, now);

    for (auto const& entry : state.recentTokens)
    {
        if (entry.first == token)
            return false;
    }

    state.recentTokens.push_back(std::make_pair(token, now));
    while (state.recentTokens.size() > kInventoryItemUseMaxRecentTokens)
        state.recentTokens.pop_front();
    return true;
}
// MB_ITEM_USE_RATE_V1_END

// MB_ITEM_SELL_SINGLE_RATE_V1_BEGIN
struct InventoryItemSellRequestState
{
    std::deque<std::chrono::steady_clock::time_point> requests;
    std::deque<std::pair<std::string, std::chrono::steady_clock::time_point>> recentTokens;
};

std::map<std::string, InventoryItemSellRequestState> sInventoryItemSellRequestStates;

void PruneInventoryItemSellRequestState(InventoryItemSellRequestState& state, std::chrono::steady_clock::time_point const now)
{
    while (!state.requests.empty() && now - state.requests.front() >= kInventoryItemSellRateWindow)
        state.requests.pop_front();
    while (!state.recentTokens.empty() && now - state.recentTokens.front().second >= kInventoryItemSellReplayTtl)
        state.recentTokens.pop_front();
    while (state.recentTokens.size() > kInventoryItemSellMaxRecentTokens)
        state.recentTokens.pop_front();
}

bool ConsumeInventoryItemSellRateLimit(Player* requester)
{
    if (!requester)
        return false;

    std::chrono::steady_clock::time_point const now = std::chrono::steady_clock::now();
    std::string const key = requester->GetName();
    auto stateIt = sInventoryItemSellRequestStates.find(key);

    if (stateIt == sInventoryItemSellRequestStates.end())
    {
        if (sInventoryItemSellRequestStates.size() >= kInventoryItemSellMaxRequesterStates)
        {
            for (auto it = sInventoryItemSellRequestStates.begin(); it != sInventoryItemSellRequestStates.end();)
            {
                PruneInventoryItemSellRequestState(it->second, now);
                if (it->second.requests.empty() && it->second.recentTokens.empty())
                    it = sInventoryItemSellRequestStates.erase(it);
                else
                    ++it;
            }
        }

        if (sInventoryItemSellRequestStates.size() >= kInventoryItemSellMaxRequesterStates)
            return false;

        stateIt = sInventoryItemSellRequestStates.emplace(key, InventoryItemSellRequestState()).first;
    }

    InventoryItemSellRequestState& state = stateIt->second;
    PruneInventoryItemSellRequestState(state, now);

    if (state.requests.size() >= kInventoryItemSellRateLimit)
        return false;

    state.requests.push_back(now);
    return true;
}

bool RegisterInventoryItemSellToken(Player* requester, std::string const& token)
{
    if (!requester || token.empty())
        return false;

    std::chrono::steady_clock::time_point const now = std::chrono::steady_clock::now();
    auto stateIt = sInventoryItemSellRequestStates.find(requester->GetName());
    if (stateIt == sInventoryItemSellRequestStates.end())
        return false;

    InventoryItemSellRequestState& state = stateIt->second;
    PruneInventoryItemSellRequestState(state, now);

    for (auto const& entry : state.recentTokens)
    {
        if (entry.first == token)
            return false;
    }

    state.recentTokens.push_back(std::make_pair(token, now));
    while (state.recentTokens.size() > kInventoryItemSellMaxRecentTokens)
        state.recentTokens.pop_front();
    return true;
}
// MB_ITEM_SELL_SINGLE_RATE_V1_END
// MB_VENDOR_BUYBACK_RATE_V1_BEGIN
struct VendorBuybackRequestState
{
    std::deque<std::chrono::steady_clock::time_point> requests;
    std::deque<std::pair<std::string, std::chrono::steady_clock::time_point>> recentTokens;
};

std::map<std::string, VendorBuybackRequestState> sVendorBuybackRequestStates;

void PruneVendorBuybackRequestState(VendorBuybackRequestState& state, std::chrono::steady_clock::time_point const now)
{
    while (!state.requests.empty() && now - state.requests.front() >= kVendorBuybackRateWindow)
        state.requests.pop_front();
    while (!state.recentTokens.empty() && now - state.recentTokens.front().second >= kVendorBuybackReplayTtl)
        state.recentTokens.pop_front();
    while (state.recentTokens.size() > kVendorBuybackMaxRecentTokens)
        state.recentTokens.pop_front();
}

bool ConsumeVendorBuybackRateLimit(Player* requester)
{
    if (!requester)
        return false;

    std::chrono::steady_clock::time_point const now = std::chrono::steady_clock::now();
    std::string const key = requester->GetName();
    auto stateIt = sVendorBuybackRequestStates.find(key);

    if (stateIt == sVendorBuybackRequestStates.end())
    {
        if (sVendorBuybackRequestStates.size() >= kVendorBuybackMaxRequesterStates)
        {
            for (auto it = sVendorBuybackRequestStates.begin(); it != sVendorBuybackRequestStates.end();)
            {
                PruneVendorBuybackRequestState(it->second, now);
                if (it->second.requests.empty() && it->second.recentTokens.empty())
                    it = sVendorBuybackRequestStates.erase(it);
                else
                    ++it;
            }
        }

        if (sVendorBuybackRequestStates.size() >= kVendorBuybackMaxRequesterStates)
            return false;

        stateIt = sVendorBuybackRequestStates.emplace(key, VendorBuybackRequestState()).first;
    }

    VendorBuybackRequestState& state = stateIt->second;
    PruneVendorBuybackRequestState(state, now);

    if (state.requests.size() >= kVendorBuybackRateLimit)
        return false;

    state.requests.push_back(now);
    return true;
}

bool RegisterVendorBuybackToken(Player* requester, std::string const& token)
{
    if (!requester || token.empty())
        return false;

    std::chrono::steady_clock::time_point const now = std::chrono::steady_clock::now();
    auto stateIt = sVendorBuybackRequestStates.find(requester->GetName());
    if (stateIt == sVendorBuybackRequestStates.end())
        return false;

    VendorBuybackRequestState& state = stateIt->second;
    PruneVendorBuybackRequestState(state, now);

    for (auto const& entry : state.recentTokens)
    {
        if (entry.first == token)
            return false;
    }

    state.recentTokens.push_back(std::make_pair(token, now));
    while (state.recentTokens.size() > kVendorBuybackMaxRecentTokens)
        state.recentTokens.pop_front();
    return true;
}
// MB_VENDOR_BUYBACK_RATE_V1_END


bool IsInventoryItemEquipSourcePositionAllowed(Player* bot, uint8 bag, uint8 slot)
{
    if (!bot)
        return false;

    if (bag == INVENTORY_SLOT_BAG_0)
        return slot >= INVENTORY_SLOT_ITEM_START && slot < INVENTORY_SLOT_ITEM_END;

    if (bag >= INVENTORY_SLOT_BAG_START && bag < INVENTORY_SLOT_BAG_END)
    {
        Bag* const container = bot->GetBagByPos(bag);
        return container && static_cast<uint32>(slot) < container->GetBagSize();
    }

    return false;
}

bool IsInventoryItemUnequipDestinationPositionAllowed(Player* bot, uint8 bag, uint8 slot)
{
    return IsInventoryItemEquipSourcePositionAllowed(bot, bag, slot);
}

bool IsInventoryItemMovePositionAllowed(Player* bot, uint8 bag, uint8 slot)
{
    if (!bot)
        return false;

    if (bag == INVENTORY_SLOT_BAG_0)
    {
        if (slot >= INVENTORY_SLOT_ITEM_START && slot < INVENTORY_SLOT_ITEM_END)
            return true;

        uint32 const keyringEnd = static_cast<uint32>(KEYRING_SLOT_START) + bot->GetMaxKeyringSize();
        return slot >= KEYRING_SLOT_START && static_cast<uint32>(slot) < keyringEnd;
    }

    if (bag >= INVENTORY_SLOT_BAG_START && bag < INVENTORY_SLOT_BAG_END)
    {
        Bag* const container = bot->GetBagByPos(bag);
        return container && static_cast<uint32>(slot) < container->GetBagSize();
    }

    return false;
}

InventoryItemMovePositionState ReadInventoryItemMovePositionState(Player* bot, uint8 bag, uint8 slot)
{
    InventoryItemMovePositionState state = {};
    if (!bot)
        return state;

    Item* const item = bot->GetItemByPos(bag, slot);
    if (!item)
        return state;

    state.present = true;
    state.guidCounter = static_cast<uint64>(item->GetGUID().GetCounter());
    state.itemId = item->GetEntry();
    state.count = item->GetCount();
    return state;
}

bool IsInventoryGuidCounter(std::string const& guid)
{
    return !guid.empty() && guid.size() <= 20 && guid.front() != '0' &&
        guid.find_first_not_of("0123456789") == std::string::npos &&
        (guid.size() < 20 || guid <= "18446744073709551615");
}

bool InventoryItemMoveStateMatchesExpected(InventoryItemMovePositionState const& state, uint32 itemId, uint32 count)
{
    if (itemId == 0 || count == 0)
        return itemId == 0 && count == 0 && !state.present;

    return state.present && state.itemId == itemId && state.count == count;
}

bool InventoryItemMoveStatesEqual(InventoryItemMovePositionState const& left, InventoryItemMovePositionState const& right)
{
    return left.present == right.present &&
        left.guidCounter == right.guidCounter &&
        left.itemId == right.itemId &&
        left.count == right.count;
}

void SendInventoryExactBagPacket(
    Player* requester,
    ChatMsg replyType,
    Player* bot,
    std::string const& requestToken,
    char const* kind,
    uint8 bag,
    uint8 slotStart,
    uint32 slotCount,
    uint32 bagItemId)
{
    if (!requester || !bot || !kind)
        return;

    std::ostringstream payload;
    payload << bot->GetName()
            << kFieldSeparator << requestToken
            << kFieldSeparator << kind
            << kFieldSeparator << static_cast<uint32>(bag)
            << kFieldSeparator << static_cast<uint32>(slotStart)
            << kFieldSeparator << slotCount
            << kFieldSeparator << bagItemId;
    SendAddonPacket(requester, replyType, "INV_BAG", payload.str());
}

void SendInventoryExactSnapshot(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& requestToken, bool versionTwo)
{
    std::string const trimmedBotName = Trim(botName);
    Player* const bot = FindAuthorizedLocalInventoryBot(requester, trimmedBotName);

    std::string const prefixPayload = trimmedBotName + std::string(1, kFieldSeparator) + requestToken;

    if (!bot)
    {
        SendAddonPacket(requester, replyType, "INV_EXACT_BEGIN", prefixPayload);
        SendAddonPacket(
            requester,
            replyType,
            "INV_EXACT_ERROR",
            prefixPayload + std::string(1, kFieldSeparator) + "NO_BOT");
        SendAddonPacket(requester, replyType, "INV_EXACT_END", prefixPayload);
        return;
    }

    PlayerbotAI* const botAI = sPlayerbotsMgr.GetPlayerbotAI(bot);
    if (!botAI || !botAI->GetSecurity() ||
        !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
    {
        SendAddonPacket(requester, replyType, "INV_EXACT_BEGIN", prefixPayload);
        SendAddonPacket(
            requester,
            replyType,
            "INV_EXACT_ERROR",
            prefixPayload + std::string(1, kFieldSeparator) + "FORBIDDEN");
        SendAddonPacket(requester, replyType, "INV_EXACT_END", prefixPayload);
        return;
    }

    SendAddonPacket(requester, replyType, "INV_EXACT_BEGIN", prefixPayload);

    SendInventoryExactBagPacket(
        requester,
        replyType,
        bot,
        requestToken,
        "BACKPACK",
        INVENTORY_SLOT_BAG_0,
        INVENTORY_SLOT_ITEM_START,
        static_cast<uint32>(INVENTORY_SLOT_ITEM_END - INVENTORY_SLOT_ITEM_START),
        0);

    for (uint8 bag = INVENTORY_SLOT_BAG_START; bag < INVENTORY_SLOT_BAG_END; ++bag)
    {
        Bag* const container = static_cast<Bag*>(bot->GetItemByPos(INVENTORY_SLOT_BAG_0, bag));
        ItemTemplate const* const proto = container ? container->GetTemplate() : nullptr;
        SendInventoryExactBagPacket(
            requester,
            replyType,
            bot,
            requestToken,
            "BAG",
            bag,
            0,
            container ? container->GetBagSize() : 0,
            proto ? proto->ItemId : 0);
    }

    SendInventoryExactBagPacket(
        requester,
        replyType,
        bot,
        requestToken,
        "KEYRING",
        INVENTORY_SLOT_BAG_0,
        KEYRING_SLOT_START,
        bot->GetMaxKeyringSize(),
        0);

    std::vector<Item*> const items = botAI->GetInventoryItems();
    uint32 itemCount = 0;
    for (Item* const item : items)
    {
        if (!item)
            continue;

        ItemTemplate const* const proto = item->GetTemplate();
        if (!proto)
            continue;

        std::ostringstream payload;
        payload << bot->GetName()
                << kFieldSeparator << requestToken
                << kFieldSeparator << static_cast<uint32>(item->GetBagSlot())
                << kFieldSeparator << static_cast<uint32>(item->GetSlot())
                << kFieldSeparator << proto->ItemId
                << kFieldSeparator << item->GetCount()
                << kFieldSeparator << (item->IsSoulBound() ? 1 : 0);
        if (versionTwo)
        {
            // Keep the item counter as decimal text on the Lua side, never a double.
            payload << kFieldSeparator << static_cast<uint64>(item->GetGUID().GetCounter())
                    << kFieldSeparator << static_cast<uint32>(proto->Class)
                    << kFieldSeparator << static_cast<uint32>(proto->Quality)
                    << kFieldSeparator << (proto->Class == ITEM_CLASS_KEY ? 1 : 0);
            if (!IsAddonPacketWithinBudget("INV_ITEM_LOC", payload.str()))
                break; // The count mismatch below rejects this snapshot.
        }
        SendAddonPacket(requester, replyType, "INV_ITEM_LOC", payload.str());
        ++itemCount;
    }

    if (versionTwo)
    {
        // Bag records include the backpack, each equipped bag slot and the keyring.
        if (itemCount != items.size())
            SendAddonPacket(requester, replyType, "INV_EXACT_ERROR", prefixPayload + std::string(1, kFieldSeparator) + "INCOMPLETE");
        else
        {
            std::ostringstream totals;
            totals << prefixPayload << kFieldSeparator << bot->GetMoney()
                   << kFieldSeparator << (2 + INVENTORY_SLOT_BAG_END - INVENTORY_SLOT_BAG_START)
                   << kFieldSeparator << itemCount;
            SendAddonPacket(requester, replyType, "INV_TOTALS", totals.str());
        }
    }

    SendAddonPacket(requester, replyType, "INV_EXACT_END", bot->GetName() + std::string(1, kFieldSeparator) + requestToken);
}

PlayerbotAI* GetBotAI(Player* bot)
{
    if (!bot)
        return nullptr;

    return sPlayerbotsMgr.GetPlayerbotAI(bot);
}

Creature* FindNearbyNpcWithFlag(Player* bot, uint32 npcFlag)
{
    PlayerbotAI* const botAI = GetBotAI(bot);
    if (!botAI || !botAI->GetAiObjectContext())
        return nullptr;

    AiObjectContext* const context = botAI->GetAiObjectContext();
    GuidVector const npcs = *context->GetValue<GuidVector>("nearest npcs");
    for (ObjectGuid const guid : npcs)
    {
        Unit* const unit = botAI->GetUnit(guid);
        if (!unit || unit->IsHostileTo(bot) || !unit->HasNpcFlag(static_cast<NPCFlags>(npcFlag)))
            continue;

        if (Creature* const creature = unit->ToCreature())
            return creature;
    }

    return nullptr;
}

Creature* FindNearbyVendorSellingItem(Player* bot, uint32 itemId, uint32& vendorSlot, uint32& vendorExtendedCost, bool& sawVendor)
{
    vendorSlot = 0;
    vendorExtendedCost = 0;
    sawVendor = false;

    PlayerbotAI* const botAI = GetBotAI(bot);
    if (!botAI || !botAI->GetAiObjectContext() || !itemId)
        return nullptr;

    AiObjectContext* const context = botAI->GetAiObjectContext();
    GuidVector const npcs = *context->GetValue<GuidVector>("nearest npcs");
    for (ObjectGuid const guid : npcs)
    {
        Creature* const creature = bot->GetNPCIfCanInteractWith(guid, UNIT_NPC_FLAG_VENDOR);
        if (!creature)
            continue;

        sawVendor = true;
        VendorItemData const* const vendorItems = creature->GetVendorItems();
        if (!vendorItems)
            continue;

        for (uint32 slot = 0; slot < vendorItems->GetItemCount(); ++slot)
        {
            VendorItem const* const vendorItem = vendorItems->GetItem(slot);
            if (vendorItem && vendorItem->item == itemId)
            {
                vendorSlot = slot;
                vendorExtendedCost = vendorItem->ExtendedCost;
                return creature;
            }
        }
    }

    return nullptr;
}

GameObject* FindNearbyGuildBank(Player* bot)
{
    PlayerbotAI* const botAI = GetBotAI(bot);
    if (!botAI || !botAI->GetAiObjectContext())
        return nullptr;

    AiObjectContext* const context = botAI->GetAiObjectContext();
    GuidVector const objects = *context->GetValue<GuidVector>("nearest game objects");
    for (ObjectGuid const guid : objects)
        if (GameObject* const go = botAI->GetGameObject(guid))
            if (bot->GetGameObjectIfCanInteractWith(go->GetGUID(), GAMEOBJECT_TYPE_GUILD_BANK))
                return go;

    return nullptr;
}

Item* FindBagItemByEntry(Player* bot, uint32 itemEntry)
{
    if (!bot || !itemEntry)
        return nullptr;

    for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
        if (Item* const item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
            if (item->GetEntry() == itemEntry)
                return item;

    for (uint8 bag = INVENTORY_SLOT_BAG_START; bag < INVENTORY_SLOT_BAG_END; ++bag)
    {
        Bag const* const pBag = (Bag*)bot->GetItemByPos(INVENTORY_SLOT_BAG_0, bag);
        if (!pBag)
            continue;

        for (uint8 slot = 0; slot < pBag->GetBagSize(); ++slot)
            if (Item* const item = bot->GetItemByPos(bag, slot))
                if (item->GetEntry() == itemEntry)
                    return item;
    }

    return nullptr;
}

Item* FindBankItemByEntry(Player* bot, uint32 itemEntry)
{
    if (!bot || !itemEntry)
        return nullptr;

    for (uint8 slot = BANK_SLOT_ITEM_START; slot < BANK_SLOT_ITEM_END; ++slot)
        if (Item* const item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
            if (item->GetEntry() == itemEntry)
                return item;

    for (uint8 bag = BANK_SLOT_BAG_START; bag < BANK_SLOT_BAG_END; ++bag)
    {
        Bag const* const pBag = (Bag*)bot->GetItemByPos(INVENTORY_SLOT_BAG_0, bag);
        if (!pBag)
            continue;

        for (uint8 slot = 0; slot < pBag->GetBagSize(); ++slot)
            if (Item* const item = bot->GetItemByPos(bag, slot))
                if (item->GetEntry() == itemEntry)
                    return item;
    }

    return nullptr;
}

void AddBankItemToSnapshot(std::map<uint32, uint32>& itemCounts, std::map<uint32, ItemTemplate const*>& itemTemplates, std::map<uint32, bool>& soulboundByEntry, Item* item)
{
    if (!item)
        return;

    ItemTemplate const* const proto = item->GetTemplate();
    if (!proto)
        return;

    uint32 const itemId = proto->ItemId;
    itemCounts[itemId] += item->GetCount();
    itemTemplates[itemId] = proto;
    if (item->IsSoulBound())
        soulboundByEntry[itemId] = true;
}

void AddItemEntryToSnapshot(std::map<uint32, uint32>& itemCounts, std::map<uint32, ItemTemplate const*>& itemTemplates, uint32 itemId, uint32 count)
{
    if (!itemId || !count)
        return;

    ItemTemplate const* const proto = sObjectMgr->GetItemTemplate(itemId);
    if (!proto)
        return;

    itemCounts[itemId] += count;
    itemTemplates[itemId] = proto;
}

int32 GetGuildBankTabWithdrawRemaining(Guild* guild, Player* player, uint8 tabId)
{
    if (!guild || !player)
        return 0;

    Guild::Member const* const member = guild->GetMember(player->GetGUID());
    if (!member)
        return 0;

    if (member->IsRank(GR_GUILDMASTER) || guild->GetLeaderGUID() == player->GetGUID())
        return std::numeric_limits<int32>::max();

    QueryResult result = CharacterDatabase.Query(
        "SELECT gbright, SlotPerDay FROM guild_bank_right "
        "WHERE guildid = {} AND TabId = {} AND rid = {}",
        guild->GetId(), uint32(tabId), uint32(member->GetRankId()));

    if (!result)
        return 0;

    Field* const fields = result->Fetch();
    uint32 const rights = fields[0].Get<uint32>();
    uint32 const slotsPerDay = fields[1].Get<uint32>();

    if ((rights & GUILD_BANK_RIGHT_VIEW_TAB) == 0 || slotsPerDay == 0)
        return 0;

    if (slotsPerDay == uint32(GUILD_WITHDRAW_SLOT_UNLIMITED))
        return std::numeric_limits<int32>::max();

    int32 const used = member->GetBankWithdrawValue(tabId);
    int64 const remaining = int64(slotsPerDay) - int64(used > 0 ? used : 0);
    return remaining > 0 ? int32(std::min<int64>(remaining, std::numeric_limits<int32>::max())) : 0;
}


int32 GetEffectiveGuildBankWithdrawRemaining(Guild* guild, Player* requester, Player* bot)
{
    if (!guild || !requester || !bot)
        return 0;

    int32 bestRemaining = 0;
    for (uint8 tabId = 0; tabId < GUILD_BANK_MAX_TABS; ++tabId)
    {
        int32 const requesterRemaining = GetGuildBankTabWithdrawRemaining(guild, requester, tabId);
        int32 const botRemaining = GetGuildBankTabWithdrawRemaining(guild, bot, tabId);
        int32 const effectiveRemaining = std::min(requesterRemaining, botRemaining);

        if (effectiveRemaining == std::numeric_limits<int32>::max())
            return effectiveRemaining;

        if (effectiveRemaining > bestRemaining)
            bestRemaining = effectiveRemaining;
    }

    return bestRemaining;
}

bool ConsumeGuildBankWithdrawSlot(Guild* guild, Player* player, uint8 tabId)
{
    if (!guild || !player)
        return false;

    int32 const remaining = GetGuildBankTabWithdrawRemaining(guild, player, tabId);
    if (remaining == std::numeric_limits<int32>::max())
        return true;

    if (remaining <= 0)
        return false;

    Guild::Member* const member = guild->GetMember(player->GetGUID());
    if (!member)
        return false;

    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
    member->UpdateBankWithdrawValue(trans, tabId, 1);
    CharacterDatabase.CommitTransaction(trans);
    return true;
}

void SendBankPackets(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& requestToken)
{
    std::string const trimmedBotName = Trim(botName);
    Player* const bot = FindAuthorizedLocalInventoryBot(requester, trimmedBotName);
    std::string const effectiveBotName = bot ? bot->GetName() : trimmedBotName;
    std::string const prefixPayload = UrlEncodeField(effectiveBotName) + std::string(1, kFieldSeparator) + requestToken;

    SendAddonPacket(requester, replyType, "BANK_BEGIN", prefixPayload);

    if (!bot)
    {
        SendAddonPacket(requester, replyType, "BANK_ERROR", prefixPayload + std::string(1, kFieldSeparator) + "NO_BOT");
        SendAddonPacket(requester, replyType, "BANK_END", prefixPayload);
        return;
    }

    if (!FindNearbyNpcWithFlag(bot, UNIT_NPC_FLAG_BANKER))
    {
        SendAddonPacket(requester, replyType, "BANK_ERROR", prefixPayload + std::string(1, kFieldSeparator) + "BANKER_NOT_FOUND");
        SendAddonPacket(requester, replyType, "BANK_END", prefixPayload);
        return;
    }

    std::map<uint32, uint32> itemCounts;
    std::map<uint32, ItemTemplate const*> itemTemplates;
    std::map<uint32, bool> soulboundByEntry;

    for (uint8 slot = BANK_SLOT_ITEM_START; slot < BANK_SLOT_ITEM_END; ++slot)
        AddBankItemToSnapshot(itemCounts, itemTemplates, soulboundByEntry, bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot));

    for (uint8 bag = BANK_SLOT_BAG_START; bag < BANK_SLOT_BAG_END; ++bag)
    {
        Bag const* const pBag = (Bag*)bot->GetItemByPos(INVENTORY_SLOT_BAG_0, bag);
        if (!pBag)
            continue;

        for (uint8 slot = 0; slot < pBag->GetBagSize(); ++slot)
            AddBankItemToSnapshot(itemCounts, itemTemplates, soulboundByEntry, bot->GetItemByPos(bag, slot));
    }

    for (auto const& entry : itemCounts)
    {
        ItemTemplate const* const proto = itemTemplates[entry.first];
        if (!proto)
            continue;

        std::string line = ChatHelper::FormatItem(proto, entry.second);
        if (soulboundByEntry[entry.first])
            line += " (soulbound)";

        SendAddonPacket(requester, replyType, "BANK_ITEM", prefixPayload + std::string(1, kFieldSeparator) + UrlEncodeField(line));
    }

    SendAddonPacket(requester, replyType, "BANK_END", prefixPayload);
}

void SendGuildBankPackets(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& requestToken)
{
    std::string const trimmedBotName = Trim(botName);
    Player* const bot = FindAuthorizedLocalInventoryBot(requester, trimmedBotName);
    std::string const effectiveBotName = bot ? bot->GetName() : trimmedBotName;
    std::string const prefixPayload = UrlEncodeField(effectiveBotName) + std::string(1, kFieldSeparator) + requestToken;

    SendAddonPacket(requester, replyType, "GBANK_BEGIN", prefixPayload);

    auto sendErrorAndEnd = [&](std::string const& reason)
    {
        SendAddonPacket(requester, replyType, "GBANK_ERROR", prefixPayload + std::string(1, kFieldSeparator) + reason);
        SendAddonPacket(requester, replyType, "GBANK_END", prefixPayload);
    };

    if (!bot)
    {
        sendErrorAndEnd("NO_BOT");
        return;
    }

    if (!bot->GetGuildId())
    {
        sendErrorAndEnd("BOT_NOT_IN_GUILD");
        return;
    }

    if (requester->GetGuildId() != bot->GetGuildId())
    {
        sendErrorAndEnd("NOT_IN_SAME_GUILD");
        return;
    }

    Guild* const guild = sGuildMgr->GetGuildById(bot->GetGuildId());
    if (!guild)
    {
        sendErrorAndEnd("BOT_NOT_IN_GUILD");
        return;
    }

    int32 const withdrawRemaining = GetEffectiveGuildBankWithdrawRemaining(guild, requester, bot);
    SendAddonPacket(
        requester,
        replyType,
        "GBANK_RIGHTS",
        prefixPayload + std::string(1, kFieldSeparator)
            + (withdrawRemaining != 0 ? "1" : "0")
            + std::string(1, kFieldSeparator)
            + std::to_string(withdrawRemaining));

    std::map<uint32, uint32> itemCounts;
    std::map<uint32, ItemTemplate const*> itemTemplates;

    for (uint8 tabId = 0; tabId < GUILD_BANK_MAX_TABS; ++tabId)
    {
        if (!guild->MemberHasTabRights(requester->GetGUID(), tabId, GUILD_BANK_RIGHT_VIEW_TAB)
            || !guild->MemberHasTabRights(bot->GetGUID(), tabId, GUILD_BANK_RIGHT_VIEW_TAB))
            continue;

        QueryResult result = CharacterDatabase.Query(
            "SELECT ii.itemEntry, ii.count "
            "FROM guild_bank_item gbi "
            "INNER JOIN item_instance ii ON ii.guid = gbi.item_guid "
            "WHERE gbi.guildid = {} AND gbi.TabId = {} "
            "ORDER BY gbi.SlotId",
            guild->GetId(), uint32(tabId));

        if (!result)
            continue;

        do
        {
            Field* const fields = result->Fetch();
            AddItemEntryToSnapshot(itemCounts, itemTemplates, fields[0].Get<uint32>(), fields[1].Get<uint32>());
        }
        while (result->NextRow());
    }

    for (auto const& entry : itemCounts)
    {
        ItemTemplate const* const proto = itemTemplates[entry.first];
        if (!proto)
            continue;

        SendAddonPacket(requester, replyType, "GBANK_ITEM", prefixPayload + std::string(1, kFieldSeparator) + UrlEncodeField(ChatHelper::FormatItem(proto, entry.second)));
    }

    SendAddonPacket(requester, replyType, "GBANK_END", prefixPayload);
}

void SendSpellbookSnapshot(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& requestToken)
{
    std::string const trimmedBotName = Trim(botName);
    Player* const bot = FindBotByName(requester, trimmedBotName);

    std::string const prefixPayload = trimmedBotName + std::string(1, kFieldSeparator) + requestToken;
    SendAddonPacket(requester, replyType, "SB_BEGIN", prefixPayload);

    if (!bot)
    {
        SendAddonPacket(requester, replyType, "SB_END", prefixPayload);
        return;
    }

    PlayerbotAI* const botAI = GetBotAI(bot);
    AiObjectContext* const context = botAI ? botAI->GetAiObjectContext() : nullptr;
    if (!context)
    {
        SendAddonPacket(requester, replyType, "SB_END", bot->GetName() + std::string(1, kFieldSeparator) + requestToken);
        return;
    }

    std::set<uint32>& skipSpells = context->GetValue<std::set<uint32>&>("skip spells list")->Get();
    std::vector<SpellbookEntryData> const entries = BuildSpellbookEntries(bot);
    for (SpellbookEntryData const& entry : entries)
    {
        bool const ignored = IsSpellbookChainIgnored(skipSpells, entry.spellId);
        std::ostringstream payload;
        payload << bot->GetName()
            << kFieldSeparator << requestToken
            << kFieldSeparator << entry.spellId
            << kFieldSeparator << (ignored ? 1 : 0);
        SendAddonPacket(requester, replyType, "SB_ITEM", payload.str());
    }

    SendAddonPacket(requester, replyType, "SB_END", bot->GetName() + std::string(1, kFieldSeparator) + requestToken);
}

void SendBotSkillPackets(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& requestToken)
{
    std::string const trimmedBotName = Trim(botName);
    Player* const bot = FindBotByName(requester, trimmedBotName);

    std::string const prefixPayload = UrlEncodeField(trimmedBotName) + std::string(1, kFieldSeparator) + requestToken;
    SendAddonPacket(requester, replyType, "BOT_SKILLS_BEGIN", prefixPayload);

    if (!bot)
    {
        SendAddonPacket(requester, replyType, "BOT_SKILLS_END", prefixPayload);
        return;
    }

    for (BotSkillEntryData const& entry : BuildBotSkillEntries(bot))
        SendAddonPacket(requester, replyType, "BOT_SKILLS_ITEM", BuildBotSkillEntryPayload(bot, requestToken, entry));

    SendAddonPacket(requester, replyType, "BOT_SKILLS_END", UrlEncodeField(bot->GetName()) + std::string(1, kFieldSeparator) + requestToken);
}

void SendBotReputationPackets(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& requestToken)
{
    std::string const trimmedBotName = Trim(botName);
    Player* const bot = FindBotByName(requester, trimmedBotName);

    std::string const prefixPayload = UrlEncodeField(trimmedBotName) + std::string(1, kFieldSeparator) + requestToken;
    SendAddonPacket(requester, replyType, "BOT_REPUTATIONS_BEGIN", prefixPayload);

    if (!bot)
    {
        SendAddonPacket(requester, replyType, "BOT_REPUTATIONS_END", prefixPayload);
        return;
    }

    for (BotReputationEntryData const& entry : BuildBotReputationEntries(bot))
        SendAddonPacket(requester, replyType, "BOT_REPUTATION_ITEM", BuildBotReputationEntryPayload(bot, requestToken, entry));

    SendAddonPacket(requester, replyType, "BOT_REPUTATIONS_END", UrlEncodeField(bot->GetName()) + std::string(1, kFieldSeparator) + requestToken);
}

void SendBotEmblemPackets(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& requestToken)
{
    static std::array<uint32, 6> const emblemIds = {{
        29434, // Badge of Justice
        40752, // Emblem of Heroism
        40753, // Emblem of Valor
        45624, // Emblem of Conquest
        47241, // Emblem of Triumph
        49426  // Emblem of Frost
    }};

    std::string const trimmedBotName = Trim(botName);
    Player* const bot = FindBotByName(requester, trimmedBotName);

    std::string const prefixPayload = UrlEncodeField(trimmedBotName) + std::string(1, kFieldSeparator) + requestToken;
    SendAddonPacket(requester, replyType, "BOT_EMBLEMS_BEGIN", prefixPayload);

    if (!bot)
    {
        SendAddonPacket(requester, replyType, "BOT_EMBLEMS_END", prefixPayload);
        return;
    }

    for (uint32 const itemId : emblemIds)
    {
        ItemTemplate const* const proto = sObjectMgr->GetItemTemplate(itemId);
        if (!proto)
            continue;

        std::ostringstream payload;
        payload << UrlEncodeField(bot->GetName())
            << kFieldSeparator << requestToken
            << kFieldSeparator << itemId
            << kFieldSeparator << bot->GetItemCount(itemId, false);
        SendAddonPacket(requester, replyType, "BOT_EMBLEM_ITEM", payload.str());
    }

    std::ostringstream moneyPayload;
    moneyPayload << UrlEncodeField(bot->GetName())
        << kFieldSeparator << requestToken
        << kFieldSeparator << bot->GetMoney();
    SendAddonPacket(requester, replyType, "BOT_EMBLEMS_MONEY", moneyPayload.str());

    SendAddonPacket(requester, replyType, "BOT_EMBLEMS_END", UrlEncodeField(bot->GetName()) + std::string(1, kFieldSeparator) + requestToken);
}

struct TrainerSpellEntryData
{
    uint32 spellId = 0;
    uint32 cost = 0;
    bool canAfford = false;
};

bool BotHasGoldCheat(Player* bot)
{
    PlayerbotAI* const botAI = GetBotAI(bot);
    return botAI && botAI->HasCheat(BotCheatMask::gold);
}

uint32 GetBotTrainerFreeMoney(Player* bot)
{
    if (!bot)
        return 0;

    PlayerbotAI* const botAI = GetBotAI(bot);
    if (!botAI)
        return bot->GetMoney();

    if (botAI->HasCheat(BotCheatMask::gold))
        return std::numeric_limits<uint32>::max();

    AiObjectContext* const context = botAI->GetAiObjectContext();
    if (!context)
        return bot->GetMoney();

    return AI_VALUE2(uint32, "free money for", static_cast<uint32>(NeedMoneyFor::spells));
}

Creature* GetSelectedTrainer(Player* requester, uint32 expectedEntry, std::string& reason)
{
    reason = "NO_TRAINER_TARGET";
    if (!requester)
        return nullptr;

    Unit* const selectedUnit = requester->GetSelectedUnit();
    Creature* const creature = selectedUnit ? selectedUnit->ToCreature() : nullptr;
    if (!creature || !creature->IsTrainer())
        return nullptr;

    if (expectedEntry && creature->GetEntry() != expectedEntry)
    {
        reason = "TRAINER_CHANGED";
        return nullptr;
    }

    if (!sObjectMgr->GetTrainer(creature->GetEntry()))
    {
        reason = "NO_TRAINER";
        return nullptr;
    }

    reason = "OK";
    return creature;
}

std::vector<TrainerSpellEntryData> BuildTrainerSpellEntries(Player* bot, Creature* trainerCreature)
{
    std::vector<TrainerSpellEntryData> entries;
    if (!bot || !trainerCreature)
        return entries;

    Trainer::Trainer* const trainer = sObjectMgr->GetTrainer(trainerCreature->GetEntry());
    if (!trainer || !trainer->IsTrainerValidForPlayer(bot))
        return entries;

    float const reputationDiscount = bot->GetReputationPriceDiscount(trainerCreature);
    uint32 const freeMoney = GetBotTrainerFreeMoney(bot);
    bool const hasGoldCheat = BotHasGoldCheat(bot);

    for (auto const& spell : trainer->GetSpells())
    {
        Trainer::Spell const* const trainerSpell = trainer->GetSpell(spell.SpellId);
        if (!trainerSpell || !trainer->CanTeachSpell(bot, trainerSpell))
            continue;

        SpellInfo const* const spellInfo = sSpellMgr->GetSpellInfo(trainerSpell->SpellId);
        if (!spellInfo)
            continue;

        TrainerSpellEntryData entry;
        entry.spellId = trainerSpell->SpellId;
        entry.cost = static_cast<uint32>(floor(trainerSpell->MoneyCost * reputationDiscount));
        entry.canAfford = hasGoldCheat || freeMoney >= entry.cost;
        entries.push_back(entry);
    }

    return entries;
}

std::string BuildTrainerHeaderPayload(std::string const& botName, std::string const& requestToken, uint32 trainerEntry, std::string const& trainerName)
{
    std::ostringstream payload;
    payload << UrlEncodeField(botName)
        << kFieldSeparator << Trim(requestToken)
        << kFieldSeparator << trainerEntry
        << kFieldSeparator << UrlEncodeField(trainerName);
    return payload.str();
}

void SendTrainerErrorPacket(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& requestToken, uint32 trainerEntry, std::string const& reason)
{
    std::ostringstream payload;
    payload << UrlEncodeField(botName)
        << kFieldSeparator << Trim(requestToken)
        << kFieldSeparator << trainerEntry
        << kFieldSeparator << UrlEncodeField(reason);
    SendAddonPacket(requester, replyType, "TRAINER_ERROR", payload.str());
}

void SendTrainerPackets(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& requestToken)
{
    std::string const trimmedBotName = Trim(botName);
    Player* const bot = FindLocalVisibleEquipmentBot(requester, trimmedBotName);
    std::string const effectiveBotName = bot ? bot->GetName() : trimmedBotName;

    std::string trainerReason;
    Creature* const trainerCreature = GetSelectedTrainer(requester, 0, trainerReason);
    uint32 const trainerEntry = trainerCreature ? trainerCreature->GetEntry() : 0;
    std::string const trainerName = trainerCreature ? trainerCreature->GetName() : "";
    std::string const headerPayload = BuildTrainerHeaderPayload(effectiveBotName, requestToken, trainerEntry, trainerName);

    SendAddonPacket(requester, replyType, "TRAINER_BEGIN", headerPayload);

    if (!bot)
    {
        SendTrainerErrorPacket(requester, replyType, effectiveBotName, requestToken, trainerEntry, "NO_BOT");
        SendAddonPacket(requester, replyType, "TRAINER_END", headerPayload);
        return;
    }

    if (!trainerCreature)
    {
        SendTrainerErrorPacket(requester, replyType, effectiveBotName, requestToken, trainerEntry, trainerReason);
        SendAddonPacket(requester, replyType, "TRAINER_END", headerPayload);
        return;
    }

    Trainer::Trainer* const trainer = sObjectMgr->GetTrainer(trainerCreature->GetEntry());
    if (!trainer || !trainer->IsTrainerValidForPlayer(bot))
    {
        SendTrainerErrorPacket(requester, replyType, effectiveBotName, requestToken, trainerEntry, "INVALID_TRAINER");
        SendAddonPacket(requester, replyType, "TRAINER_END", headerPayload);
        return;
    }

    for (TrainerSpellEntryData const& entry : BuildTrainerSpellEntries(bot, trainerCreature))
    {
        std::ostringstream payload;
        payload << UrlEncodeField(bot->GetName())
            << kFieldSeparator << Trim(requestToken)
            << kFieldSeparator << trainerEntry
            << kFieldSeparator << entry.spellId
            << kFieldSeparator << entry.cost
            << kFieldSeparator << (entry.canAfford ? "1" : "0");
        SendAddonPacket(requester, replyType, "TRAINER_ITEM", payload.str());
    }

    SendAddonPacket(requester, replyType, "TRAINER_END", headerPayload);
}

bool LearnTrainerSpell(Player* bot, SpellInfo const* spellInfo, uint32 cost, std::string& reason)
{
    if (!bot || !spellInfo)
    {
        reason = "NO_SPELL";
        return false;
    }

    if (!BotHasGoldCheat(bot))
    {
        if (GetBotTrainerFreeMoney(bot) < cost)
        {
            reason = "TOO_EXPENSIVE";
            return false;
        }

        bot->ModifyMoney(-static_cast<int32>(cost));
    }

    if (spellInfo->HasEffect(SPELL_EFFECT_LEARN_SPELL))
        bot->CastSpell(bot, spellInfo->Id, true);
    else
        bot->learnSpell(spellInfo->Id, false);

    reason = "OK";
    return true;
}

void SendTrainerLearnResult(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& requestToken, uint32 trainerEntry, std::string const& spellIdValue, bool ok, std::string const& reason, uint32 learnedCount, uint32 spent)
{
    std::ostringstream payload;
    payload << UrlEncodeField(botName)
        << kFieldSeparator << Trim(requestToken)
        << kFieldSeparator << trainerEntry
        << kFieldSeparator << UrlEncodeField(Trim(spellIdValue))
        << kFieldSeparator << (ok ? "OK" : "ERR")
        << kFieldSeparator << UrlEncodeField(reason)
        << kFieldSeparator << learnedCount
        << kFieldSeparator << spent;
    SendAddonPacket(requester, replyType, "TRAINER_LEARN", payload.str());
}

void RunTrainerLearnCommand(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& requestToken, std::string const& trainerEntryValue, std::string const& spellIdValue)
{
    std::string const trimmedBotName = Trim(botName);
    std::string const token = Trim(requestToken);
    uint32 expectedTrainerEntry = 0;
    TryParseUint32Field(Trim(trainerEntryValue), 1, std::numeric_limits<uint32>::max(), expectedTrainerEntry);

    std::string const requestedSpell = ToUpper(Trim(spellIdValue));
    bool const learnAll = requestedSpell == "ALL";
    uint32 requestedSpellId = 0;
    if (!learnAll)
        TryParseUint32Field(requestedSpell, 1, std::numeric_limits<uint32>::max(), requestedSpellId);

    Player* const bot = FindLocalVisibleEquipmentBot(requester, trimmedBotName);
    std::string const effectiveBotName = bot ? bot->GetName() : trimmedBotName;

    if (!bot)
    {
        SendTrainerLearnResult(requester, replyType, effectiveBotName, token, expectedTrainerEntry, spellIdValue, false, "NO_BOT", 0, 0);
        return;
    }

    PlayerbotAI* const botAI = GetBotAI(bot);
    if (!botAI || !botAI->GetSecurity() ||
        !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
    {
        SendTrainerLearnResult(requester, replyType, effectiveBotName, token, expectedTrainerEntry, spellIdValue, false, "FORBIDDEN", 0, 0);
        return;
    }

    if (!expectedTrainerEntry)
    {
        SendTrainerLearnResult(requester, replyType, effectiveBotName, token, expectedTrainerEntry, spellIdValue, false, "NO_TRAINER", 0, 0);
        return;
    }

    if (!learnAll && !requestedSpellId)
    {
        SendTrainerLearnResult(requester, replyType, effectiveBotName, token, expectedTrainerEntry, spellIdValue, false, "NO_SPELL", 0, 0);
        return;
    }

    std::string trainerReason;
    Creature* const trainerCreature = GetSelectedTrainer(requester, expectedTrainerEntry, trainerReason);
    if (!trainerCreature)
    {
        SendTrainerLearnResult(requester, replyType, effectiveBotName, token, expectedTrainerEntry, spellIdValue, false, trainerReason, 0, 0);
        return;
    }

    Trainer::Trainer* const trainer = sObjectMgr->GetTrainer(trainerCreature->GetEntry());
    if (!trainer || !trainer->IsTrainerValidForPlayer(bot))
    {
        SendTrainerLearnResult(requester, replyType, effectiveBotName, token, expectedTrainerEntry, spellIdValue, false, "INVALID_TRAINER", 0, 0);
        return;
    }

    uint32 learnedCount = 0;
    uint32 spent = 0;
    std::string reason = "NO_MATCHING_SPELL";

    if (learnAll)
    {
        uint32 const maxPasses = static_cast<uint32>(trainer->GetSpells().size());
        for (uint32 pass = 0; pass < maxPasses; ++pass)
        {
            std::vector<TrainerSpellEntryData> const entries = BuildTrainerSpellEntries(bot, trainerCreature);
            uint32 learnedThisPass = 0;

            for (TrainerSpellEntryData const& entry : entries)
            {
                SpellInfo const* const spellInfo = sSpellMgr->GetSpellInfo(entry.spellId);
                std::string learnReason;
                if (LearnTrainerSpell(bot, spellInfo, entry.cost, learnReason))
                {
                    ++learnedCount;
                    ++learnedThisPass;
                    spent += entry.cost;
                    reason = "OK";
                }
                else if (learnReason != "OK" && learnedCount == 0)
                    reason = learnReason;
            }

            if (learnedThisPass == 0)
                break;
        }
    }
    else
    {
        std::vector<TrainerSpellEntryData> const entries = BuildTrainerSpellEntries(bot, trainerCreature);
        for (TrainerSpellEntryData const& entry : entries)
        {
            if (entry.spellId != requestedSpellId)
                continue;

            SpellInfo const* const spellInfo = sSpellMgr->GetSpellInfo(entry.spellId);
            std::string learnReason;
            if (LearnTrainerSpell(bot, spellInfo, entry.cost, learnReason))
            {
                ++learnedCount;
                spent += entry.cost;
                reason = "OK";
            }
            else if (learnReason != "OK")
                reason = learnReason;

            break;
        }
    }

    SendTrainerLearnResult(requester, replyType, effectiveBotName, token, expectedTrainerEntry, spellIdValue, learnedCount > 0, reason, learnedCount, spent);
}

void SendProfessionRecipePackets(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& skillIdValue, std::string const& requestToken)
{
    std::string const trimmedBotName = Trim(botName);
    uint32 skillId = 0;
    TryParseUint32Field(Trim(skillIdValue), 1, std::numeric_limits<uint32>::max(), skillId);
    Player* const bot = FindBotByName(requester, trimmedBotName);

    std::ostringstream beginPayload;
    beginPayload << UrlEncodeField(trimmedBotName) << kFieldSeparator << requestToken << kFieldSeparator << skillId;
    SendAddonPacket(requester, replyType, "PROFESSION_RECIPES_BEGIN", beginPayload.str());

    if (!bot || !skillId)
    {
        SendAddonPacket(requester, replyType, "PROFESSION_RECIPES_END", beginPayload.str());
        return;
    }

    for (ProfessionRecipeEntryData const& entry : BuildProfessionRecipeEntries(bot, skillId))
    {
        std::ostringstream payload;
        payload << UrlEncodeField(bot->GetName())
            << kFieldSeparator << requestToken
            << kFieldSeparator << skillId
            << kFieldSeparator << entry.spellId
            << kFieldSeparator << entry.itemId
            << kFieldSeparator << UrlEncodeField(entry.difficulty)
            << kFieldSeparator << entry.craftable
            << kFieldSeparator << UrlEncodeField(entry.materials);
        SendAddonPacket(requester, replyType, "PROFESSION_RECIPES_ITEM", payload.str());
    }

    std::ostringstream endPayload;
    endPayload << UrlEncodeField(bot->GetName()) << kFieldSeparator << requestToken << kFieldSeparator << skillId;
    SendAddonPacket(requester, replyType, "PROFESSION_RECIPES_END", endPayload.str());
}

struct OutfitSetSnapshot
{
    std::string name;
    std::vector<std::string> items;
};

std::string BuildOutfitRawLine(OutfitSetSnapshot const& outfit)
{
    std::ostringstream out;
    out << outfit.name << ":";

    for (std::string const& item : outfit.items)
    {
        if (!item.empty())
            out << ' ' << item;
    }

    return out.str();
}

void AppendOutfitItemLink(OutfitSetSnapshot& outfit, uint32 itemEntry)
{
    if (!itemEntry)
        return;

    ItemTemplate const* const proto = sObjectMgr->GetItemTemplate(itemEntry);
    if (!proto)
        return;

    outfit.items.push_back(ChatHelper::FormatItem(proto, 1));
}

std::vector<uint32> ParseOutfitItemEntries(std::string const& value)
{
    std::vector<uint32> entries;
    std::stringstream in(value);
    std::string item;

    while (std::getline(in, item, ','))
    {
        item = Trim(item);
        if (item.empty())
            continue;

        uint32 itemEntry = 0;
        if (TryParseUint32Field(item, 1, std::numeric_limits<uint32>::max(), itemEntry))
            entries.push_back(itemEntry);
    }

    return entries;
}

std::vector<OutfitSetSnapshot> BuildOutfitSnapshots(Player* bot)
{
    std::vector<OutfitSetSnapshot> outfits;
    if (!bot)
        return outfits;

    PlayerbotAI* const botAI = sPlayerbotsMgr.GetPlayerbotAI(bot);
    if (!botAI)
        return outfits;

    auto* context = botAI->GetAiObjectContext();
    if (!context)
        return outfits;

    std::vector<std::string>& savedOutfits = AI_VALUE(std::vector<std::string>&, "outfit list");

    for (std::string const& savedOutfit : savedOutfits)
    {
        std::string const trimmed = Trim(savedOutfit);
        if (trimmed.empty())
            continue;

        size_t const separator = trimmed.find('=');
        if (separator == std::string::npos)
            continue;

        OutfitSetSnapshot outfit;
        outfit.name = Trim(trimmed.substr(0, separator));
        if (outfit.name.empty())
            outfit.name = "Outfit";

        std::vector<uint32> const entries = ParseOutfitItemEntries(trimmed.substr(separator + 1));
        for (uint32 const itemEntry : entries)
            AppendOutfitItemLink(outfit, itemEntry);

        outfits.push_back(outfit);
    }

    return outfits;
}

Player* FindAuthorizedLocalOutfitBot(Player* requester, std::string const& botName)
{
    if (!requester || !requester->GetSession() || !requester->IsInWorld() ||
        requester->IsBeingTeleported())
        return nullptr;

    Player* const bot = FindLocalVisibleEquipmentBot(requester, botName);
    if (!bot || !bot->GetSession() || !bot->IsInWorld() || bot->IsBeingTeleported() ||
        bot->GetMap() != requester->GetMap())
        return nullptr;

    PlayerbotAI* const botAI = GetBotAI(bot);
    if (!botAI || !botAI->GetSecurity() ||
        !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
        return nullptr;

    return bot;
}

void SendOutfitPackets(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& requestToken)
{
    std::string const trimmedBotName = Trim(botName);
    Player* const bot = FindAuthorizedLocalOutfitBot(requester, trimmedBotName);
    std::string const effectiveBotName = bot ? bot->GetName() : trimmedBotName;
    std::string const headerPayload = UrlEncodeField(effectiveBotName) + std::string(1, kFieldSeparator) + Trim(requestToken);

    SendStateAddonPacket(requester, replyType, "OUTFITS_BEGIN", headerPayload);

    if (bot)
    {
        std::vector<OutfitSetSnapshot> const outfits = BuildOutfitSnapshots(bot);
        for (OutfitSetSnapshot const& outfit : outfits)
        {
            std::ostringstream payload;
            payload << UrlEncodeField(bot->GetName())
                << kFieldSeparator << Trim(requestToken)
                << kFieldSeparator << UrlEncodeField(BuildOutfitRawLine(outfit));

            SendStateAddonPacket(requester, replyType, "OUTFITS_ITEM", payload.str());
        }
    }

    SendStateAddonPacket(requester, replyType, "OUTFITS_END", headerPayload);
}

bool AppendOutfitFramedPacket(
    std::vector<std::pair<std::string, std::string>>& packets,
    std::string const& opcode,
    std::string const& payload)
{
    if (!IsAddonPacketWithinBudget(opcode, payload))
        return false;

    packets.emplace_back(opcode, payload);
    return true;
}

bool SendOutfitFramedPackets(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& requestToken)
{
    std::string const trimmedBotName = Trim(botName);
    Player* const bot = FindAuthorizedLocalOutfitBot(requester, trimmedBotName);
    std::string const effectiveBotName = bot ? bot->GetName() : trimmedBotName;
    std::vector<OutfitSetSnapshot> const outfits = bot ? BuildOutfitSnapshots(bot) : std::vector<OutfitSetSnapshot>();

    if (outfits.size() > kMaxOutfitFrameSets)
        return false;

    std::string const encodedBotName = UrlEncodeField(effectiveBotName);
    std::string const token = Trim(requestToken);
    std::vector<std::pair<std::string, std::string>> packets;

    std::ostringstream beginPayload;
    beginPayload << encodedBotName
        << kFieldSeparator << token
        << kFieldSeparator << outfits.size();
    if (!AppendOutfitFramedPacket(packets, "OUTFITS_FBEGIN", beginPayload.str()))
        return false;

    for (std::size_t outfitOffset = 0; outfitOffset < outfits.size(); ++outfitOffset)
    {
        std::string const encodedLine = UrlEncodeField(BuildOutfitRawLine(outfits[outfitOffset]));
        std::size_t encodedOffset = 0;
        std::size_t partIndex = 1;

        while (encodedOffset < encodedLine.size())
        {
            if (partIndex > kMaxOutfitFramePartsPerSet)
                return false;

            std::size_t chunkLength = std::min<std::size_t>(
                kMaxEncodedFieldLength,
                encodedLine.size() - encodedOffset);

            std::string partPayload;
            while (chunkLength > 0)
            {
                bool const isFinal = encodedOffset + chunkLength == encodedLine.size();
                std::ostringstream payload;
                payload << encodedBotName
                    << kFieldSeparator << token
                    << kFieldSeparator << (outfitOffset + 1)
                    << kFieldSeparator << partIndex
                    << kFieldSeparator << (isFinal ? 1 : 0)
                    << kFieldSeparator << encodedLine.substr(encodedOffset, chunkLength);

                partPayload = payload.str();
                if (IsAddonPacketWithinBudget("OUTFITS_FPART", partPayload))
                    break;

                --chunkLength;
            }

            if (chunkLength == 0 || !AppendOutfitFramedPacket(packets, "OUTFITS_FPART", partPayload))
                return false;

            encodedOffset += chunkLength;
            ++partIndex;
        }
    }

    std::ostringstream endPayload;
    endPayload << encodedBotName
        << kFieldSeparator << token
        << kFieldSeparator << outfits.size();
    if (!AppendOutfitFramedPacket(packets, "OUTFITS_FEND", endPayload.str()))
        return false;

    for (std::pair<std::string, std::string> const& packet : packets)
    {
        if (!SendStateAddonPacket(requester, replyType, packet.first, packet.second))
            return false;
    }

    return true;
}

struct OutfitCommandParts
{
    std::string name;
    std::string action;
};

OutfitCommandParts ParseOutfitCommandSuffix(std::string const& suffix)
{
    OutfitCommandParts parts;

    std::string const cleaned = Trim(suffix);
    std::size_t const lastSpace = cleaned.find_last_of(' ');
    if (lastSpace == std::string::npos || lastSpace == 0 || lastSpace + 1 >= cleaned.size())
        return parts;

    parts.name = Trim(cleaned.substr(0, lastSpace));
    parts.action = ToUpper(Trim(cleaned.substr(lastSpace + 1)));
    return parts;
}

bool IsAllowedOutfitCommandSuffix(std::string const& suffix)
{
    OutfitCommandParts const parts = ParseOutfitCommandSuffix(suffix);
    if (parts.name.empty())
        return false;

    return parts.action == "EQUIP" || parts.action == "REPLACE" || parts.action == "UPDATE" || parts.action == "RESET";
}



std::string SanitizeOutfitCommandSuffix(std::string suffix)
{
    suffix.erase(std::remove(suffix.begin(), suffix.end(), '\r'), suffix.end());
    suffix.erase(std::remove(suffix.begin(), suffix.end(), '\n'), suffix.end());
    return Trim(suffix);
}

std::vector<uint32> CollectCurrentEquippedOutfitEntries(Player* bot)
{
    std::set<uint32> uniqueEntries;

    if (bot)
    {
        for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
        {
            Item const* const item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
            if (item && item->GetEntry())
                uniqueEntries.insert(item->GetEntry());
        }
    }

    return std::vector<uint32>(uniqueEntries.begin(), uniqueEntries.end());
}

bool SaveOutfitEntries(PlayerbotAI* botAI, std::string const& outfitName, std::vector<uint32> const& entries)
{
    if (!botAI)
        return false;

    auto* context = botAI->GetAiObjectContext();
    if (!context)
        return false;

    std::string const name = Trim(outfitName);
    if (name.empty())
        return false;

    std::vector<std::string>& savedOutfits = AI_VALUE(std::vector<std::string>&, "outfit list");

    for (std::vector<std::string>::iterator it = savedOutfits.begin(); it != savedOutfits.end(); ++it)
    {
        std::string const existing = Trim(*it);
        std::size_t const separator = existing.find('=');
        std::string const existingName = Trim(separator == std::string::npos ? existing : existing.substr(0, separator));
        if (existingName == name)
        {
            savedOutfits.erase(it);
            break;
        }
    }

    if (entries.empty())
        return true;

    std::ostringstream out;
    out << name << '=';
    for (std::size_t index = 0; index < entries.size(); ++index)
    {
        if (index)
            out << ',';
        out << entries[index];
    }

    savedOutfits.push_back(out.str());
    return true;
}

bool ApplyBridgeNativeOutfitCommand(Player* bot, std::string const& suffix, bool persist)
{
    if (!bot)
        return false;

    OutfitCommandParts const parts = ParseOutfitCommandSuffix(suffix);
    if (parts.name.empty())
        return false;

    PlayerbotAI* const botAI = sPlayerbotsMgr.GetPlayerbotAI(bot);
    if (!botAI)
        return false;

    if (parts.action == "EQUIP" || parts.action == "REPLACE")
    {
        std::vector<uint32> entries;

        {
            auto* context = botAI->GetAiObjectContext();
            if (!context)
                return false;

            std::string const outfitName = Trim(parts.name);
            if (outfitName.empty())
                return false;

            std::vector<std::string>& savedOutfits = AI_VALUE(std::vector<std::string>&, "outfit list");
            for (std::string const& savedOutfit : savedOutfits)
            {
                std::string const existing = Trim(savedOutfit);
                std::size_t const separator = existing.find('=');
                if (separator == std::string::npos)
                    continue;

                std::string const existingName = Trim(existing.substr(0, separator));
                if (existingName != outfitName)
                    continue;

                entries = ParseOutfitItemEntries(existing.substr(separator + 1));
                break;
            }
        }

        if (entries.empty())
            return false;

        auto findItemByEntry = [bot](uint32 itemEntry) -> Item*
        {
            if (!bot || !itemEntry)
                return nullptr;

            for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
            {
                Item* const item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
                if (item && item->GetEntry() == itemEntry)
                    return item;
            }

            for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
            {
                Item* const item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
                if (item && item->GetEntry() == itemEntry)
                    return item;
            }

            for (uint8 bag = INVENTORY_SLOT_BAG_START; bag < INVENTORY_SLOT_BAG_END; ++bag)
            {
                Bag* const pBag = (Bag*)bot->GetItemByPos(INVENTORY_SLOT_BAG_0, bag);
                if (!pBag)
                    continue;

                for (uint32 slot = 0; slot < pBag->GetBagSize(); ++slot)
                {
                    Item* const item = bot->GetItemByPos(bag, slot);
                    if (item && item->GetEntry() == itemEntry)
                        return item;
                }
            }

            return nullptr;
        };

        auto equipItemByEntry = [bot, &findItemByEntry](uint32 itemEntry) -> bool
        {
            if (!bot || !bot->GetSession() || !itemEntry)
                return false;

            Item* const item = findItemByEntry(itemEntry);
            if (!item)
                return false;

            ItemTemplate const* const itemProto = item->GetTemplate();
            if (!itemProto)
                return false;

            if (itemProto->InventoryType == INVTYPE_AMMO)
            {
                bot->SetAmmo(itemProto->ItemId);
                return true;
            }

            if (itemProto->Class == ITEM_CLASS_CONTAINER)
                return false;

            if (item->GetBagSlot() == INVENTORY_SLOT_BAG_0 &&
                item->GetSlot() >= EQUIPMENT_SLOT_START &&
                item->GetSlot() < EQUIPMENT_SLOT_END)
            {
                return true;
            }

            ObjectGuid const itemGuid = item->GetGUID();
            uint8 const sourceBag = item->GetBagSlot();
            uint8 const sourceSlot = item->GetSlot();

            WorldPacket packet(CMSG_AUTOEQUIP_ITEM, 2);
            packet << sourceBag << sourceSlot;

            WorldPackets::Item::AutoEquipItem nicePacket(std::move(packet));
            nicePacket.Read();
            bot->GetSession()->HandleAutoEquipItemOpcode(nicePacket);

            Item* const equippedItem = bot->GetItemByGuid(itemGuid);
            return equippedItem &&
                equippedItem->GetBagSlot() == INVENTORY_SLOT_BAG_0 &&
                equippedItem->GetSlot() >= EQUIPMENT_SLOT_START &&
                equippedItem->GetSlot() < EQUIPMENT_SLOT_END;
        };

        if (parts.action == "REPLACE")
        {
            for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
            {
                Item* const item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
                if (!item)
                    continue;

                uint16 const sourcePos = item->GetPos();
                if (bot->CanUnequipItem(sourcePos, true) != EQUIP_ERR_OK)
                    return false;

                ItemPosCountVec destination;
                if (bot->CanStoreItem(NULL_BAG, NULL_SLOT, destination, item, false) != EQUIP_ERR_OK)
                    return false;

                ObjectGuid const itemGuid = item->GetGUID();

                WorldPacket packet(CMSG_AUTOSTORE_BAG_ITEM, 3);
                packet << uint8(INVENTORY_SLOT_BAG_0) << slot << uint8(NULL_BAG);

                WorldPackets::Item::AutoStoreBagItem nicePacket(std::move(packet));
                nicePacket.Read();
                bot->GetSession()->HandleAutoStoreBagItemOpcode(nicePacket);

                Item* const storedItem = bot->GetItemByGuid(itemGuid);
                if (!storedItem ||
                    bot->IsEquipmentPos(storedItem->GetPos()) ||
                    !IsInventoryItemUnequipDestinationPositionAllowed(bot, storedItem->GetBagSlot(), storedItem->GetSlot()))
                {
                    return false;
                }
            }
        }

        for (uint32 const itemEntry : entries)
        {
            if (!equipItemByEntry(itemEntry))
                return false;
        }

        return true;
    }

    if (parts.action == "UPDATE")
    {
        std::vector<uint32> const entries = CollectCurrentEquippedOutfitEntries(bot);
        if (entries.empty())
            return false;

        if (!SaveOutfitEntries(botAI, parts.name, entries))
            return false;

        if (persist)
            PlayerbotRepository::instance().Save(botAI);
        return true;
    }

    if (parts.action == "RESET")
    {
        if (!SaveOutfitEntries(botAI, parts.name, std::vector<uint32>()))
            return false;

        if (persist)
            PlayerbotRepository::instance().Save(botAI);
        return true;
    }

    return false;
}

void SetPlayerbotFeedbackRoute(PlayerbotAI* botAI, Player* requester, bool addonRoute)
{
    if (!botAI || !requester)
        return;

    std::string const routeCommand = PLAYERBOT_CONFIG(CommandPrefix, commandPrefix) + (addonRoute ? "#a " : "#w ");
    botAI->HandleCommand(CHAT_MSG_PARTY, routeCommand, requester);
}

bool ExecuteSilentBotCommand(Player* requester, Player* bot, std::string const& command)
{
    if (!requester || !bot || command.empty())
        return false;

    PlayerbotAI* const botAI = sPlayerbotsMgr.GetPlayerbotAI(bot);
    if (!botAI)
        return false;

    std::string const routedCommand = PLAYERBOT_CONFIG(CommandPrefix, commandPrefix) + "#a " + command;
    botAI->HandleCommand(CHAT_MSG_WHISPER, routedCommand, requester);
    return true;
}

uint32 MoveMatchingBagItemsToBank(Player* bot, uint32 itemId, uint32 requestedCount, std::string& reason)
{
    if (!bot || !itemId)
    {
        reason = "BAD_REQUEST";
        return 0;
    }

    if (!FindNearbyNpcWithFlag(bot, UNIT_NPC_FLAG_BANKER))
    {
        reason = "BANKER_NOT_FOUND";
        return 0;
    }

    uint32 moved = 0;
    while (Item* const item = FindBagItemByEntry(bot, itemId))
    {
        uint32 const stackCount = item->GetCount();
        ItemPosCountVec dest;
        InventoryResult const msg = bot->CanBankItem(NULL_BAG, NULL_SLOT, dest, item, false);
        if (msg != EQUIP_ERR_OK)
        {
            reason = "BANK_FULL";
            return moved;
        }

        bot->RemoveItem(item->GetBagSlot(), item->GetSlot(), true);
        bot->BankItem(dest, item, true);
        moved += stackCount;

        if (requestedCount > 0 && moved >= requestedCount)
            break;
    }

    if (!moved)
        reason = "ITEM_NOT_FOUND";

    return moved;
}

uint32 MoveMatchingBankItemsToBags(Player* bot, uint32 itemId, uint32 requestedCount, std::string& reason)
{
    if (!bot || !itemId)
    {
        reason = "BAD_REQUEST";
        return 0;
    }

    if (!FindNearbyNpcWithFlag(bot, UNIT_NPC_FLAG_BANKER))
    {
        reason = "BANKER_NOT_FOUND";
        return 0;
    }

    uint32 moved = 0;
    while (Item* const item = FindBankItemByEntry(bot, itemId))
    {
        uint32 const stackCount = item->GetCount();
        ItemPosCountVec dest;
        InventoryResult const msg = bot->CanStoreItem(NULL_BAG, NULL_SLOT, dest, item, false);
        if (msg != EQUIP_ERR_OK)
        {
            reason = "BAGS_FULL";
            return moved;
        }

        bot->RemoveItem(item->GetBagSlot(), item->GetSlot(), true);
        bot->StoreItem(dest, item, true);
        moved += stackCount;

        if (requestedCount > 0 && moved >= requestedCount)
            break;
    }

    if (!moved)
        reason = "ITEM_NOT_FOUND";

    return moved;
}

bool TryDepositGuildBankStack(
    Guild* guild,
    Player* requester,
    Player* bot,
    uint8 playerBag,
    uint8 playerSlot,
    ObjectGuid const& itemGuid,
    bool& hasAuthorizedTab)
{
    hasAuthorizedTab = false;
    if (!guild || !requester || !bot)
        return false;

    for (uint8 tabId = 0; tabId < GUILD_BANK_MAX_TABS; ++tabId)
    {
        if (!guild->MemberHasTabRights(
                requester->GetGUID(), tabId, GUILD_BANK_RIGHT_DEPOSIT_ITEM) ||
            !guild->MemberHasTabRights(
                bot->GetGUID(), tabId, GUILD_BANK_RIGHT_DEPOSIT_ITEM))
        {
            continue;
        }

        hasAuthorizedTab = true;
        guild->SwapItemsWithInventory(
            bot, false, tabId, 255, playerBag, playerSlot, 0);

        Item* const remaining = bot->GetItemByPos(playerBag, playerSlot);
        if (!remaining || remaining->GetGUID() != itemGuid)
            return true;
    }

    return false;
}
uint32 MoveMatchingBagItemsToGuildBank(Player* requester, Player* bot, uint32 itemId, uint32 requestedCount, std::string& reason)
{
    if (!requester || !bot || !itemId)
    {
        reason = "BAD_REQUEST";
        return 0;
    }

    if (!bot->GetGuildId())
    {
        reason = "BOT_NOT_IN_GUILD";
        return 0;
    }

    if (requester->GetGuildId() != bot->GetGuildId())
    {
        reason = "NOT_IN_SAME_GUILD";
        return 0;
    }

    Guild* const guild = sGuildMgr->GetGuildById(bot->GetGuildId());
    if (!guild)
    {
        reason = "BOT_NOT_IN_GUILD";
        return 0;
    }

    if (!FindNearbyGuildBank(bot))
    {
        reason = "GUILD_BANK_NOT_FOUND";
        return 0;
    }


    uint32 moved = 0;
    while (Item* const item = FindBagItemByEntry(bot, itemId))
    {
        uint32 const stackCount = item->GetCount();
        uint8 const playerSlot = item->GetSlot();
        uint8 const playerBag = item->GetBagSlot();
        ObjectGuid const itemGuid = item->GetGUID();

        bool hasAuthorizedTab = false;
        if (!TryDepositGuildBankStack(
                guild, requester, bot, playerBag, playerSlot, itemGuid, hasAuthorizedTab))
        {
            reason = hasAuthorizedTab ? "GUILD_BANK_FULL" : "NO_GUILD_BANK_RIGHTS";
            return moved;
        }

        moved += stackCount;

        if (requestedCount > 0 && moved >= requestedCount)
            break;
    }

    if (!moved)
        reason = "ITEM_NOT_FOUND";

    return moved;
}

uint32 MoveMatchingGuildBankItemsToBags(Player* requester, Player* bot, uint32 itemId, uint32 requestedCount, std::string& reason)
{
    if (!requester || !bot || !itemId)
    {
        reason = "BAD_REQUEST";
        return 0;
    }

    if (!bot->GetGuildId())
    {
        reason = "BOT_NOT_IN_GUILD";
        return 0;
    }

    if (requester->GetGuildId() != bot->GetGuildId())
    {
        reason = "NOT_IN_SAME_GUILD";
        return 0;
    }

    Guild* const guild = sGuildMgr->GetGuildById(bot->GetGuildId());
    if (!guild)
    {
        reason = "BOT_NOT_IN_GUILD";
        return 0;
    }

    if (!FindNearbyGuildBank(bot))
    {
        reason = "GUILD_BANK_NOT_FOUND";
        return 0;
    }

    if (GetEffectiveGuildBankWithdrawRemaining(guild, requester, bot) == 0)
    {
        reason = "NO_GUILD_BANK_RIGHTS";
        return 0;
    }

    QueryResult result = CharacterDatabase.Query(
        "SELECT gbi.TabId, gbi.SlotId, ii.count "
        "FROM guild_bank_item gbi "
        "INNER JOIN item_instance ii ON ii.guid = gbi.item_guid "
        "WHERE gbi.guildid = {} AND ii.itemEntry = {} "
        "ORDER BY gbi.TabId, gbi.SlotId",
        guild->GetId(), itemId);

    if (!result)
    {
        reason = "ITEM_NOT_FOUND";
        return 0;
    }

    bool foundAny = false;
    bool foundWithdrawable = false;
    uint32 moved = 0;

    do
    {
        Field* const fields = result->Fetch();
        uint8 const tabId = fields[0].Get<uint8>();
        uint8 const slotId = fields[1].Get<uint8>();
        uint32 const stackCount = fields[2].Get<uint32>();
        foundAny = true;

        if (GetGuildBankTabWithdrawRemaining(guild, requester, tabId) == 0
            || GetGuildBankTabWithdrawRemaining(guild, bot, tabId) == 0)
            continue;

        foundWithdrawable = true;

        uint32 splitCount = 0;
        if (requestedCount > 0)
        {
            uint32 const remainingRequest = requestedCount > moved ? requestedCount - moved : 0;
            if (!remainingRequest)
                break;

            splitCount = std::min(stackCount, remainingRequest);
            if (splitCount >= stackCount)
                splitCount = 0;
        }

        uint32 const before = bot->GetItemCount(itemId, false);
        guild->SwapItemsWithInventory(bot, true, tabId, slotId, NULL_BAG, NULL_SLOT, splitCount);
        uint32 const after = bot->GetItemCount(itemId, false);

        if (after > before)
        {
            moved += after - before;
            if (requester->GetGUID() != bot->GetGUID())
                ConsumeGuildBankWithdrawSlot(guild, requester, tabId);
        }

        if (requestedCount > 0 && moved >= requestedCount)
            break;
    }
    while (result->NextRow());

    if (!moved)
    {
        if (!foundAny)
            reason = "ITEM_NOT_FOUND";
        else if (!foundWithdrawable)
            reason = "NO_GUILD_BANK_RIGHTS";
        else
            reason = "BAGS_FULL";
    }

    return moved;
}

// Item usage can describe a token's reward instead of its active quest objective.
// Sales remove a whole stack. Count only carried items, never banked or socketed ones.
bool WouldSellQuestObjective(Player const* bot, Item const* item)
{
    if (!bot || !item)
        return true;

    uint32 const itemId = item->GetEntry();
    uint32 required = 0;
    for (uint16 slot = 0; slot < MAX_QUEST_LOG_SIZE; ++slot)
    {
        uint32 const questId = bot->GetQuestSlotQuestId(slot);
        if (!questId)
            continue;

        QuestStatus const status = bot->GetQuestStatus(questId);
        if (status != QUEST_STATUS_INCOMPLETE && status != QUEST_STATUS_COMPLETE)
            continue;

        Quest const* const quest = sObjectMgr->GetQuestTemplate(questId);
        if (!quest)
            continue;

        for (uint8 i = 0; i < QUEST_ITEM_OBJECTIVES_COUNT; ++i)
            if (quest->RequiredItemId[i] == itemId)
                required = std::max(required, quest->RequiredItemCount[i]);
    }

    if (!required)
        return false;

    uint32 const carried = bot->GetItemCount(itemId, false);
    return carried < item->GetCount() || carried - item->GetCount() < required;
}

bool IsBridgeSellGreyCandidate(PlayerbotAI* botAI, Item* item)
{
    if (!botAI || !item)
        return false;

    ItemTemplate const* const proto = item->GetTemplate();
    if (!proto)
        return false;

    if (proto->Quality != ITEM_QUALITY_POOR || !proto->SellPrice)
        return false;

    if (proto->Class == ITEM_CLASS_QUEST || proto->Class == ITEM_CLASS_KEY)
        return false;

    // Keep the same explicit protection already enforced by the addon.
    if (item->GetEntry() == 6948)
        return false;

    // An active quest objective can require a poor-quality sellable item whose
    // template is not ITEM_CLASS_QUEST. Reuse Playerbots' audited item-usage
    // classification and keep the item when it is currently needed for a quest.
    AiObjectContext* const context = botAI->GetAiObjectContext();
    if (!context)
        return false;

    ItemUsage const usage = context->GetValue<ItemUsage>("item usage", item->GetEntry())->Get();
    if (usage == ITEM_USAGE_QUEST || WouldSellQuestObjective(botAI->GetBot(), item))
        return false;

    return true;
}

Creature* FindNearbyInteractiveVendor(Player* bot)
{
    PlayerbotAI* const botAI = GetBotAI(bot);
    if (!bot || !botAI || !botAI->GetAiObjectContext())
        return nullptr;

    AiObjectContext* const context = botAI->GetAiObjectContext();
    GuidVector const npcs = *context->GetValue<GuidVector>("nearest npcs");
    for (ObjectGuid const guid : npcs)
    {
        Creature* const creature = bot->GetNPCIfCanInteractWith(guid, UNIT_NPC_FLAG_VENDOR);
        if (creature)
            return creature;
    }

    return nullptr;
}

void CollectBridgeSellGreyCandidate(PlayerbotAI* botAI, Item* item, std::vector<ObjectGuid>& itemGuids)
{
    if (IsBridgeSellGreyCandidate(botAI, item))
        itemGuids.push_back(item->GetGUID());
}

// Sell one entire stack through the native handler. A disappearing stack alone
// does not prove payment: the core puts it in buyback before ModifyMoney().
bool SellVerifiedInventoryStack(Player* bot, PlayerbotAI* botAI, Creature* vendor, Item* item, std::string& reason)
{
    if (bot->GetTradeData())
    {
        reason = "TRADE_ACTIVE";
        return false;
    }

    ItemTemplate const* proto = item->GetTemplate();
    if (!proto || !proto->SellPrice || !item->GetCount())
    {
        reason = "FAILED";
        return false;
    }

    uint32 const before = bot->GetMoney();
    uint32 const count = item->GetCount();
    uint64 const upperBalance = static_cast<uint64>(before) + static_cast<uint64>(proto->SellPrice) * count;
    uint32 const trialCap = sWorld->getIntConfig(CONFIG_TRIAL_MONEY_CAP);
    if (upperBalance >= MAX_MONEY_AMOUNT ||
        (trialCap && bot->GetSession()->IsTrialAccount() && upperBalance > trialCap))
    {
        reason = "MONEY_LIMIT";
        return false;
    }

    ObjectGuid const guid = item->GetGUID();
    uint8 const bag = item->GetBagSlot();
    uint8 const slot = item->GetSlot();
    bool const fixedGold = botAI->HasCheat(BotCheatMask::gold);
    WorldPacket packet(CMSG_SELL_ITEM);
    packet << vendor->GetGUID() << guid << count;
    WorldPackets::Item::SellItem sellPacket(std::move(packet));
    sellPacket.Read();
    bot->GetSession()->HandleSellItemOpcode(sellPacket);

    // Never dereference the original item after the handler.
    uint32 const after = bot->GetMoney();
    Item* const remaining = bot->GetItemByPos(bag, slot);
    if (remaining && remaining->GetGUID() == guid && remaining->GetCount() == count && after == before)
    {
        reason = "FAILED";
        return false;
    }

    // Playerbots intentionally keeps a fixed balance in gold cheat mode.
    if (fixedGold && after > before)
        bot->SetMoney(before);

    // Durability can reduce the actual price. Read it from this instance,
    // not from a different stack with the same template.
    for (uint32 index = BUYBACK_SLOT_START; index < BUYBACK_SLOT_END; ++index)
    {
        Item* const entry = bot->GetItemFromBuyBackSlot(index);
        if (!entry || entry->GetGUID() != guid)
            continue;

        uint32 const price = bot->GetUInt32Value(PLAYER_FIELD_BUYBACK_PRICE_1 + index - BUYBACK_SLOT_START);
        if (!remaining && entry->GetCount() == count && after > before && after - before == price)
            return true;
        break;
    }

    // Do not retry, refund or recreate an item after an uncertain mutation.
    reason = "SALE_UNVERIFIED";
    return false;
}

uint32 SellGreyBagItems(Player* bot, std::string& reason)
{
    if (!bot || !bot->GetSession())
    {
        reason = "BAD_REQUEST";
        return 0;
    }

    // Do not sell items or merge stacks while a trade offer is active.
    if (bot->GetTradeData())
    {
        reason = "TRADE_ACTIVE";
        return 0;
    }

    Creature* const vendor = FindNearbyInteractiveVendor(bot);
    if (!vendor)
    {
        reason = "VENDOR_NOT_FOUND";
        return 0;
    }

    PlayerbotAI* const botAI = GetBotAI(bot);
    if (!botAI || !botAI->GetAiObjectContext())
    {
        reason = "FAILED";
        return 0;
    }

    std::vector<ObjectGuid> itemGuids;

    // Snapshot candidate GUIDs before invoking the sell handler so inventory
    // mutations cannot invalidate the bag iteration.
    for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
        CollectBridgeSellGreyCandidate(botAI, bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot), itemGuids);

    for (uint8 bag = INVENTORY_SLOT_BAG_START; bag < INVENTORY_SLOT_BAG_END; ++bag)
    {
        Bag* const pBag = static_cast<Bag*>(bot->GetItemByPos(INVENTORY_SLOT_BAG_0, bag));
        if (!pBag)
            continue;

        for (uint8 slot = 0; slot < pBag->GetBagSize(); ++slot)
            CollectBridgeSellGreyCandidate(botAI, pBag->GetItemByPos(slot), itemGuids);
    }

    if (itemGuids.empty())
    {
        reason = "ITEM_NOT_FOUND";
        return 0;
    }

    uint32 sold = 0;

    for (ObjectGuid const itemGuid : itemGuids)
    {
        Item* const item = bot->GetItemByGuid(itemGuid);
        if (!IsBridgeSellGreyCandidate(botAI, item))
            continue;

        uint32 const count = item->GetCount();
        if (!SellVerifiedInventoryStack(bot, botAI, vendor, item, reason))
            return sold; // Keep the confirmed count and report the interruption.
        sold += count;
    }

    // Match native bulk-sale consolidation only after a confirmed sale outside trade.
    if (sold && !bot->GetTradeData())
        botAI->ConsolidateItems();

    if (!sold && reason.empty())
        reason = "FAILED";

    return sold;
}

void AddBridgeCraftOutputsFromSpellInfo(SpellInfo const* spellInfo, std::set<uint32>& itemIds)
{
    if (!spellInfo)
        return;

    for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
    {
        SpellEffectInfo const& effect = spellInfo->Effects[i];
        if ((effect.Effect == SPELL_EFFECT_CREATE_ITEM || effect.Effect == SPELL_EFFECT_CREATE_ITEM_2) &&
            effect.ItemType > 0)
            itemIds.insert(static_cast<uint32>(effect.ItemType));
    }
}

void AddBridgeCraftOutputsFromSpell(uint32 spellId, std::set<uint32>& itemIds,
                                    std::set<uint32>* visitedSpellIds = nullptr)
{
    std::set<uint32> visitedSpells;
    std::vector<uint32> pendingSpells;
    pendingSpells.push_back(spellId);

    while (!pendingSpells.empty())
    {
        uint32 const currentSpellId = pendingSpells.back();
        pendingSpells.pop_back();

        if (!currentSpellId || !visitedSpells.insert(currentSpellId).second)
            continue;

        SpellInfo const* const spellInfo = sSpellMgr->GetSpellInfo(currentSpellId);
        if (!spellInfo)
            continue;

        if (visitedSpellIds)
            visitedSpellIds->insert(currentSpellId);

        AddBridgeCraftOutputsFromSpellInfo(spellInfo, itemIds);

        // Follow the complete TriggerSpell graph. The visited set prevents
        // cycles while preserving every concrete create-item output reachable
        // from a profession or recipe spell.
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            uint32 const triggerSpell = spellInfo->Effects[i].TriggerSpell;
            if (triggerSpell && visitedSpells.find(triggerSpell) == visitedSpells.end())
                pendingSpells.push_back(triggerSpell);
        }
    }
}

uint32 GetBridgeRecipeSkillId(ItemTemplate const* recipe)
{
    if (!recipe || recipe->Class != ITEM_CLASS_RECIPE)
        return 0;

    switch (recipe->SubClass)
    {
        case ITEM_SUBCLASS_LEATHERWORKING_PATTERN: return SKILL_LEATHERWORKING;
        case ITEM_SUBCLASS_TAILORING_PATTERN: return SKILL_TAILORING;
        case ITEM_SUBCLASS_ENGINEERING_SCHEMATIC: return SKILL_ENGINEERING;
        case ITEM_SUBCLASS_BLACKSMITHING: return SKILL_BLACKSMITHING;
        case ITEM_SUBCLASS_COOKING_RECIPE: return SKILL_COOKING;
        case ITEM_SUBCLASS_ALCHEMY_RECIPE: return SKILL_ALCHEMY;
        case ITEM_SUBCLASS_FIRST_AID_MANUAL: return SKILL_FIRST_AID;
        case ITEM_SUBCLASS_ENCHANTING_FORMULA: return SKILL_ENCHANTING;
        case ITEM_SUBCLASS_JEWELCRAFTING_RECIPE: return SKILL_JEWELCRAFTING;
        case ITEM_SUBCLASS_FISHING_MANUAL: return SKILL_FISHING;
        default: return 0;
    }
}

std::array<SkillType, 14> const& GetBridgeCraftProtectionSkills()
{
    static std::array<SkillType, 14> const skills = {
        SKILL_ALCHEMY,
        SKILL_ENCHANTING,
        SKILL_SKINNING,
        SKILL_TAILORING,
        SKILL_LEATHERWORKING,
        SKILL_ENGINEERING,
        SKILL_HERBALISM,
        SKILL_INSCRIPTION,
        SKILL_MINING,
        SKILL_BLACKSMITHING,
        SKILL_COOKING,
        SKILL_FIRST_AID,
        SKILL_FISHING,
        SKILL_JEWELCRAFTING
    };

    return skills;
}

using BridgeReferenceLootRows = std::map<uint32, std::vector<std::pair<uint32, uint32>>>;

BridgeReferenceLootRows BuildBridgeReferenceLootRows()
{
    BridgeReferenceLootRows rows;

    QueryResult result = WorldDatabase.Query(
        "SELECT Entry, Item, Reference FROM reference_loot_template");
    if (!result)
        return rows;

    do
    {
        Field* const fields = result->Fetch();
        uint32 const entryId = fields[0].Get<uint32>();
        uint32 const itemId = fields[1].Get<uint32>();
        uint32 const referenceId = fields[2].Get<uint32>();

        if (entryId)
            rows[entryId].push_back({itemId, referenceId});
    } while (result->NextRow());

    return rows;
}

BridgeReferenceLootRows BuildBridgeLootTableRows(char const* tableName)
{
    BridgeReferenceLootRows rows;

    QueryResult result = WorldDatabase.Query(
        "SELECT Entry, Item, Reference FROM {}", tableName);
    if (!result)
        return rows;

    do
    {
        Field* const fields = result->Fetch();
        uint32 const entryId = fields[0].Get<uint32>();
        uint32 const itemId = fields[1].Get<uint32>();
        uint32 const referenceId = fields[2].Get<uint32>();

        if (entryId)
            rows[entryId].push_back({itemId, referenceId});
    } while (result->NextRow());

    return rows;
}

void AddBridgeReferenceLootOutputs(std::set<uint32> const& initialReferences,
                                   BridgeReferenceLootRows const& referenceRows,
                                   std::set<uint32>& itemIds)
{
    std::set<uint32> visitedReferences;
    std::vector<uint32> pendingReferences(initialReferences.begin(), initialReferences.end());

    while (!pendingReferences.empty())
    {
        uint32 const referenceId = pendingReferences.back();
        pendingReferences.pop_back();

        if (!referenceId || !visitedReferences.insert(referenceId).second)
            continue;

        auto const rowsIt = referenceRows.find(referenceId);
        if (rowsIt == referenceRows.end())
            continue;

        for (auto const& row : rowsIt->second)
        {
            if (row.first)
                itemIds.insert(row.first);

            if (row.second && visitedReferences.find(row.second) == visitedReferences.end())
                pendingReferences.push_back(row.second);
        }
    }
}

void AddBridgeLootEntryOutputs(uint32 entryId,
                               BridgeReferenceLootRows const& lootRows,
                               BridgeReferenceLootRows const& referenceRows,
                               std::set<uint32>& itemIds)
{
    auto const rowsIt = lootRows.find(entryId);
    if (!entryId || rowsIt == lootRows.end())
        return;

    std::set<uint32> references;
    for (auto const& row : rowsIt->second)
    {
        if (row.first)
            itemIds.insert(row.first);

        if (row.second)
            references.insert(row.second);
    }

    AddBridgeReferenceLootOutputs(references, referenceRows, itemIds);
}

void AddBridgeCraftAndSpellLootOutputs(uint32 spellId,
                                       BridgeReferenceLootRows const& spellLootRows,
                                       BridgeReferenceLootRows const& referenceRows,
                                       std::set<uint32>& itemIds)
{
    std::set<uint32> visitedSpellIds;
    AddBridgeCraftOutputsFromSpell(spellId, itemIds, &visitedSpellIds);

    for (uint32 const visitedSpellId : visitedSpellIds)
        AddBridgeLootEntryOutputs(visitedSpellId, spellLootRows, referenceRows, itemIds);
}

void AddBridgeLootTableOutputs(char const* tableName,
                               BridgeReferenceLootRows const& referenceRows,
                               std::set<uint32>& itemIds)
{
    QueryResult result = WorldDatabase.Query("SELECT Item, Reference FROM {}", tableName);
    if (!result)
        return;

    std::set<uint32> references;
    do
    {
        Field* const fields = result->Fetch();
        uint32 const itemId = fields[0].Get<uint32>();
        uint32 const referenceId = fields[1].Get<uint32>();

        if (itemId)
            itemIds.insert(itemId);

        if (referenceId)
            references.insert(referenceId);
    } while (result->NextRow());

    AddBridgeReferenceLootOutputs(references, referenceRows, itemIds);
}
std::map<uint32, std::set<uint32>> const& GetBridgeCraftOutputsBySkill()
{
    // The source data is process-wide and immutable for normal runtime use.
    // Function-local static initialization is thread-safe, so the expensive
    // SkillLineAbility, item-template, and loot-table scans run only once.
    static std::map<uint32, std::set<uint32>> const outputsBySkill = []()
    {
        std::map<uint32, std::set<uint32>> outputs;

        BridgeReferenceLootRows const referenceLootRows = BuildBridgeReferenceLootRows();
        BridgeReferenceLootRows const spellLootRows =
            BuildBridgeLootTableRows("spell_loot_template");

        for (SkillType const skill : GetBridgeCraftProtectionSkills())
        {
            uint32 const skillId = static_cast<uint32>(skill);
            std::set<uint32>& skillOutputs = outputs[skillId];

            for (SkillLineAbilityEntry const* const ability : GetSkillLineAbilitiesBySkillLine(skillId))
            {
                if (ability)
                    AddBridgeCraftAndSpellLootOutputs(
                        ability->Spell, spellLootRows, referenceLootRows, skillOutputs);
            }
        }

        // Conservative recipe fallback audited from Playerbots. Scan the item
        // template store once, then attach each recognized recipe output to the
        // corresponding profession set. Random spell-loot outputs and every
        // reachable TriggerSpell are covered by the same helper.
        std::vector<ItemTemplate*> const* const itemTemplates = sObjectMgr->GetItemTemplateStoreFast();
        if (itemTemplates)
        {
            for (ItemTemplate const* const recipe : *itemTemplates)
            {
                uint32 const skillId = GetBridgeRecipeSkillId(recipe);
                auto const outputIt = outputs.find(skillId);
                if (!skillId || outputIt == outputs.end())
                    continue;

                for (uint8 i = 0; i < MAX_ITEM_PROTO_SPELLS; ++i)
                {
                    uint32 const spellId = recipe->Spells[i].SpellId;
                    if (spellId)
                        AddBridgeCraftAndSpellLootOutputs(
                            spellId, spellLootRows, referenceLootRows, outputIt->second);
                }
            }
        }

        // Prospecting, milling, and disenchanting use dedicated loot templates.
        // Include every possible output and follow reference_loot_template
        // recursively in the same process-wide cache used by SELL_VENDOR.
        AddBridgeLootTableOutputs(
            "prospecting_loot_template", referenceLootRows,
            outputs[static_cast<uint32>(SKILL_JEWELCRAFTING)]);
        AddBridgeLootTableOutputs(
            "milling_loot_template", referenceLootRows,
            outputs[static_cast<uint32>(SKILL_INSCRIPTION)]);
        AddBridgeLootTableOutputs(
            "disenchant_loot_template", referenceLootRows,
            outputs[static_cast<uint32>(SKILL_ENCHANTING)]);

        return outputs;
    }();

    return outputsBySkill;
}

std::set<uint32> BuildBridgeCraftProtectedItemIds(PlayerbotAI* botAI)
{
    std::set<uint32> itemIds;
    if (!botAI)
        return itemIds;

    std::map<uint32, std::set<uint32>> const& outputsBySkill = GetBridgeCraftOutputsBySkill();

    for (SkillType const skill : GetBridgeCraftProtectionSkills())
    {
        if (!botAI->HasSkill(skill))
            continue;

        auto const outputIt = outputsBySkill.find(static_cast<uint32>(skill));
        if (outputIt != outputsBySkill.end())
            itemIds.insert(outputIt->second.begin(), outputIt->second.end());
    }

    return itemIds;
}

bool IsBridgeSellVendorCandidate(Player* bot, PlayerbotAI* botAI, Item* item,
                                 std::set<uint32> const& protectedCraftItemIds)
{
    if (!bot || !botAI || !item)
        return false;

    ItemTemplate const* const proto = item->GetTemplate();
    if (!proto || !proto->SellPrice)
        return false;

    if (proto->Class == ITEM_CLASS_QUEST || proto->Class == ITEM_CLASS_KEY)
        return false;

    if (item->GetEntry() == 6948)
        return false;

    // Fail-safe workaround for the audited Playerbots ammo-class condition bug.
    if (proto->Class == ITEM_CLASS_PROJECTILE)
        return false;

    // Exact signed-craft protection.
    if (item->GetGuidValue(ITEM_FIELD_CREATOR) == bot->GetGUID())
        return false;

    // Conservative protection for unsigned/stackable profession outputs.
    if (protectedCraftItemIds.find(item->GetEntry()) != protectedCraftItemIds.end())
        return false;

    AiObjectContext* const context = botAI->GetAiObjectContext();
    if (!context)
        return false;

    ItemUsage const usage = context->GetValue<ItemUsage>("item usage", item->GetEntry())->Get();
    return usage == ITEM_USAGE_VENDOR && !WouldSellQuestObjective(bot, item);
}

void CollectBridgeSellVendorCandidate(Player* bot, PlayerbotAI* botAI, Item* item,
                                      std::set<uint32> const& protectedCraftItemIds,
                                      std::vector<ObjectGuid>& itemGuids)
{
    if (IsBridgeSellVendorCandidate(bot, botAI, item, protectedCraftItemIds))
        itemGuids.push_back(item->GetGUID());
}

uint32 SellVendorBagItems(Player* bot, std::string& reason)
{
    if (!bot || !bot->GetSession())
    {
        reason = "BAD_REQUEST";
        return 0;
    }

    // Do not sell items or merge stacks while a trade offer is active.
    if (bot->GetTradeData())
    {
        reason = "TRADE_ACTIVE";
        return 0;
    }

    Creature* const vendor = FindNearbyInteractiveVendor(bot);
    if (!vendor)
    {
        reason = "VENDOR_NOT_FOUND";
        return 0;
    }

    PlayerbotAI* const botAI = GetBotAI(bot);
    if (!botAI || !botAI->GetAiObjectContext())
    {
        reason = "FAILED";
        return 0;
    }

    std::set<uint32> const protectedCraftItemIds = BuildBridgeCraftProtectedItemIds(botAI);
    std::vector<ObjectGuid> itemGuids;

    // Snapshot GUIDs before native selling. Uncertainty means keep.
    for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
        CollectBridgeSellVendorCandidate(
            bot, botAI, bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot), protectedCraftItemIds, itemGuids);

    for (uint8 bag = INVENTORY_SLOT_BAG_START; bag < INVENTORY_SLOT_BAG_END; ++bag)
    {
        Bag* const pBag = static_cast<Bag*>(bot->GetItemByPos(INVENTORY_SLOT_BAG_0, bag));
        if (!pBag)
            continue;

        for (uint8 slot = 0; slot < pBag->GetBagSize(); ++slot)
            CollectBridgeSellVendorCandidate(
                bot, botAI, pBag->GetItemByPos(slot), protectedCraftItemIds, itemGuids);
    }

    if (itemGuids.empty())
    {
        reason = "ITEM_NOT_FOUND";
        return 0;
    }

    uint32 sold = 0;

    for (ObjectGuid const itemGuid : itemGuids)
    {
        Item* const item = bot->GetItemByGuid(itemGuid);
        if (!IsBridgeSellVendorCandidate(bot, botAI, item, protectedCraftItemIds))
            continue;

        uint32 const count = item->GetCount();
        if (!SellVerifiedInventoryStack(bot, botAI, vendor, item, reason))
            return sold; // Keep the confirmed count and report the interruption.
        sold += count;
    }

    // Match native bulk-sale consolidation only after a confirmed sale outside trade.
    if (sold && !bot->GetTradeData())
        botAI->ConsolidateItems();

    if (!sold && reason.empty())
        reason = "FAILED";

    return sold;
}

uint32 BuyMatchingVendorItem(Player* bot, uint32 itemId, uint32 requestedCount, std::string& reason)
{
    if (!bot || !itemId)
    {
        reason = "BAD_REQUEST";
        return 0;
    }

    ItemTemplate const* const proto = sObjectMgr->GetItemTemplate(itemId);
    if (!proto)
    {
        reason = "ITEM_NOT_FOUND";
        return 0;
    }

    uint32 vendorSlot = 0;
    uint32 vendorExtendedCost = 0;
    bool sawVendor = false;
    Creature* const vendor = FindNearbyVendorSellingItem(bot, itemId, vendorSlot, vendorExtendedCost, sawVendor);
    if (!vendor)
    {
        reason = sawVendor ? "VENDOR_DOES_NOT_SELL_ITEM" : "VENDOR_NOT_FOUND";
        return 0;
    }

    uint32 const desired = requestedCount > 0 ? requestedCount : 1;
    uint32 bought = 0;
    for (uint32 i = 0; i < desired; ++i)
    {
        uint32 const price = uint32(std::floor(proto->BuyPrice * bot->GetReputationPriceDiscount(vendor)));
        if (price > 0 && bot->GetMoney() < price)
        {
            reason = "NOT_ENOUGH_MONEY";
            break;
        }

        uint32 const oldCount = bot->GetItemCount(itemId, false);
        bot->BuyItemFromVendorSlot(vendor->GetGUID(), vendorSlot, itemId, 1, NULL_BAG, NULL_SLOT);
        uint32 const newCount = bot->GetItemCount(itemId, false);
        if (newCount <= oldCount)
        {
            reason = vendorExtendedCost > 0 ? "VENDOR_REQUIRES_SPECIAL_CURRENCY" : "BUY_FAILED";
            break;
        }

        bought += newCount - oldCount;
    }

    return bought;
}

struct ItemActionRateState
{
    std::deque<std::chrono::steady_clock::time_point> requests;
};

std::map<std::string, ItemActionRateState> sItemActionRateStates;

bool ConsumeItemActionRateLimit(Player* requester)
{
    if (!requester)
        return false;

    std::chrono::steady_clock::time_point const now = std::chrono::steady_clock::now();
    std::string const key = requester->GetName();
    ItemActionRateState& state = sItemActionRateStates[key];

    while (!state.requests.empty() && now - state.requests.front() >= kItemActionRateWindow)
        state.requests.pop_front();

    if (state.requests.size() >= kItemActionRateLimit)
        return false;

    state.requests.push_back(now);

    if (sItemActionRateStates.size() > 512)
    {
        for (auto it = sItemActionRateStates.begin(); it != sItemActionRateStates.end();)
        {
            while (!it->second.requests.empty() && now - it->second.requests.front() >= kItemActionRateWindow)
                it->second.requests.pop_front();

            if (it->second.requests.empty() && it->first != key)
                it = sItemActionRateStates.erase(it);
            else
                ++it;
        }
    }

    return true;
}

// MB_TALENT_APPLY_V1_BEGIN
struct TalentApplyRateState
{
    std::deque<std::chrono::steady_clock::time_point> requests;
    std::deque<std::pair<std::string, std::chrono::steady_clock::time_point>> recentTokens;
};

std::map<std::string, TalentApplyRateState> sTalentApplyRateStates;

bool ConsumeTalentApplyRateLimit(Player* requester)
{
    if (!requester)
        return false;

    std::chrono::steady_clock::time_point const now = std::chrono::steady_clock::now();
    std::string const key = requester->GetName();
    auto stateIt = sTalentApplyRateStates.find(key);

    if (stateIt == sTalentApplyRateStates.end())
    {
        if (sTalentApplyRateStates.size() >= kTalentApplyMaxRequesterStates)
        {
            for (auto it = sTalentApplyRateStates.begin(); it != sTalentApplyRateStates.end();)
            {
                while (!it->second.requests.empty() && now - it->second.requests.front() >= kTalentApplyRateWindow)
                    it->second.requests.pop_front();
                while (!it->second.recentTokens.empty() && now - it->second.recentTokens.front().second >= kTalentApplyReplayTtl)
                    it->second.recentTokens.pop_front();

                if (it->second.requests.empty() && it->second.recentTokens.empty())
                    it = sTalentApplyRateStates.erase(it);
                else
                    ++it;
            }
        }

        if (sTalentApplyRateStates.size() >= kTalentApplyMaxRequesterStates)
            return false;

        stateIt = sTalentApplyRateStates.emplace(key, TalentApplyRateState{}).first;
    }

    TalentApplyRateState& state = stateIt->second;
    while (!state.requests.empty() && now - state.requests.front() >= kTalentApplyRateWindow)
        state.requests.pop_front();

    if (state.requests.size() >= kTalentApplyRateLimit)
        return false;

    state.requests.push_back(now);
    return true;
}

bool RegisterTalentApplyToken(Player* requester, std::string const& token)
{
    if (!requester || !IsValidRequestToken(token))
        return false;

    std::chrono::steady_clock::time_point const now = std::chrono::steady_clock::now();
    std::string const key = requester->GetName();
    auto stateIt = sTalentApplyRateStates.find(key);
    if (stateIt == sTalentApplyRateStates.end())
        return false;

    TalentApplyRateState& state = stateIt->second;
    while (!state.recentTokens.empty() && now - state.recentTokens.front().second >= kTalentApplyReplayTtl)
        state.recentTokens.pop_front();

    for (auto const& entry : state.recentTokens)
        if (entry.first == token)
            return false;

    state.recentTokens.push_back({token, now});
    while (state.recentTokens.size() > kTalentApplyMaxRecentTokens)
        state.recentTokens.pop_front();

    return true;
}

bool ValidateTalentApplyBuild(
    Player* bot,
    std::string const& build,
    std::vector<std::vector<uint32>>& parsed,
    std::array<uint32, 3>& expectedTabs)
{
    parsed.clear();
    expectedTabs = {0, 0, 0};

    if (!bot || build.empty() || build.size() > kMaxTalentApplyBuildLength)
        return false;

    std::array<std::string, 3> sections;
    std::size_t const firstDash = build.find('-');
    if (firstDash == std::string::npos)
        return false;
    std::size_t const secondDash = build.find('-', firstDash + 1);
    if (secondDash == std::string::npos || build.find('-', secondDash + 1) != std::string::npos)
        return false;

    sections[0] = build.substr(0, firstDash);
    sections[1] = build.substr(firstDash + 1, secondDash - firstDash - 1);
    sections[2] = build.substr(secondDash + 1);
    if (sections[0].empty() || sections[1].empty() || sections[2].empty())
        return false;

    std::array<std::vector<TalentEntry const*>, 3> classTalents;
    uint32 const classMask = bot->getClassMask();

    for (uint32 index = 0; index < sTalentStore.GetNumRows(); ++index)
    {
        TalentEntry const* const talent = sTalentStore.LookupEntry(index);
        if (!talent)
            continue;

        TalentTabEntry const* const tab = sTalentTabStore.LookupEntry(talent->TalentTab);
        if (!tab || tab->tabpage >= classTalents.size() || !(tab->ClassMask & classMask))
            continue;

        classTalents[tab->tabpage].push_back(talent);
    }

    std::map<uint32, uint32> requestedRanks;
    uint32 requestedPoints = 0;
    for (std::size_t tabIndex = 0; tabIndex < classTalents.size(); ++tabIndex)
    {
        std::sort(classTalents[tabIndex].begin(), classTalents[tabIndex].end(),
            [](TalentEntry const* left, TalentEntry const* right)
            {
                return left->Row != right->Row ? left->Row < right->Row : left->Col < right->Col;
            });

        if (sections[tabIndex].size() != classTalents[tabIndex].size())
            return false;

        for (std::size_t talentIndex = 0; talentIndex < sections[tabIndex].size(); ++talentIndex)
        {
            char const value = sections[tabIndex][talentIndex];
            if (value < '0' || value > '5')
                return false;

            uint32 const requestedRank = static_cast<uint32>(value - '0');
            TalentEntry const* const talent = classTalents[tabIndex][talentIndex];

            uint32 maxRank = 0;
            for (uint32 spellId : talent->RankID)
                if (spellId)
                    ++maxRank;

            if (requestedRank > maxRank)
                return false;

            requestedRanks[talent->TalentID] = requestedRank;
            expectedTabs[tabIndex] += requestedRank;
            requestedPoints += requestedRank;
        }
    }

    for (std::size_t tabIndex = 0; tabIndex < classTalents.size(); ++tabIndex)
    {
        uint32 pointsInPriorRows = 0;
        std::size_t talentIndex = 0;
        while (talentIndex < classTalents[tabIndex].size())
        {
            uint32 const row = classTalents[tabIndex][talentIndex]->Row;
            uint32 pointsInRow = 0;

            while (talentIndex < classTalents[tabIndex].size() &&
                   classTalents[tabIndex][talentIndex]->Row == row)
            {
                TalentEntry const* const talent = classTalents[tabIndex][talentIndex];
                uint32 const requestedRank =
                    static_cast<uint32>(sections[tabIndex][talentIndex] - '0');

                if (requestedRank)
                {
                    if (pointsInPriorRows < talent->Row * MAX_TALENT_RANK)
                        return false;

                    if (talent->DependsOn)
                    {
                        auto const dependency = requestedRanks.find(talent->DependsOn);
                        if (dependency == requestedRanks.end() ||
                            dependency->second <= talent->DependsOnRank)
                            return false;
                    }
                }

                pointsInRow += requestedRank;
                ++talentIndex;
            }

            pointsInPriorRows += pointsInRow;
        }
    }

    if (!requestedPoints || requestedPoints > bot->CalculateTalentsPoints())
        return false;

    parsed = PlayerbotAIConfig::ParseTempTalentsOrder(bot->getClass(), build);
    if (parsed.empty())
        return false;

    uint32 parsedPoints = 0;
    for (std::vector<uint32> const& entry : parsed)
    {
        if (entry.size() != 4 || entry[0] >= expectedTabs.size() || !entry[3] || entry[3] > MAX_TALENT_RANK)
            return false;
        parsedPoints += entry[3];
    }

    return parsedPoints == requestedPoints;
}

void RunTalentApplyCommand(
    Player* requester,
    ChatMsg replyType,
    std::string const& botName,
    std::string const& requestToken,
    std::string const& build)
{
    std::string const trimmedBotName = Trim(botName);
    std::string const token = Trim(requestToken);
    Player* const bot = FindBotByName(requester, trimmedBotName);
    std::string const effectiveBotName = bot ? bot->GetName() : trimmedBotName;
    PlayerbotAI* const botAI = bot ? GetBotAI(bot) : nullptr;

    std::string reason = "OK";
    std::array<uint32, 3> expectedTabs = {0, 0, 0};
    std::array<uint32, 3> actualTabs = {0, 0, 0};
    std::vector<std::vector<uint32>> parsed;

    if (!requester || !requester->GetSession())
        reason = "BAD_REQUEST";
    else if (!ConsumeTalentApplyRateLimit(requester))
        reason = "RATE_LIMIT";
    else if (!RegisterTalentApplyToken(requester, token))
        reason = "DUPLICATE";
    else if (!bot)
        reason = "NO_BOT";
    else if (!bot->GetSession() || !bot->IsInWorld())
        reason = "BOT_UNAVAILABLE";
    else if (!botAI)
        reason = "NO_AI";
    else if (!botAI->GetSecurity() ||
             !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
        reason = "FORBIDDEN";
    else if (!ValidateTalentApplyBuild(bot, build, parsed, expectedTabs))
        reason = "INVALID_BUILD";
    else
    {
        PlayerbotFactory::InitTalentsByParsedSpecLink(bot, parsed, true);
        actualTabs = BuildTalentTabPoints(bot);

        if (actualTabs != expectedTabs)
            reason = "VERIFY_FAILED";
        else
            botAI->ResetStrategies();
    }

    std::string const status = reason == "OK" ? "OK" : "ERR";
    std::ostringstream payload;
    payload << token
        << kFieldSeparator << UrlEncodeField(effectiveBotName)
        << kFieldSeparator << status
        << kFieldSeparator << UrlEncodeField(reason)
        << kFieldSeparator << actualTabs[0]
        << kFieldSeparator << actualTabs[1]
        << kFieldSeparator << actualTabs[2];

    SendAddonPacket(requester, replyType, "TALENT_APPLY_RESULT", payload.str());
}
// MB_TALENT_APPLY_V1_END
// MB_TALENT_SPEC_APPLY_V1_BEGIN
struct TalentSpecApplyRateState
{
    std::deque<std::chrono::steady_clock::time_point> requests;
    std::deque<std::pair<std::string, std::chrono::steady_clock::time_point>> recentTokens;
};

std::map<std::string, TalentSpecApplyRateState> sTalentSpecApplyRateStates;

bool ConsumeTalentSpecApplyRateLimit(Player* requester)
{
    if (!requester)
        return false;

    std::chrono::steady_clock::time_point const now = std::chrono::steady_clock::now();
    std::string const key = requester->GetName();
    auto stateIt = sTalentSpecApplyRateStates.find(key);

    if (stateIt == sTalentSpecApplyRateStates.end())
    {
        if (sTalentSpecApplyRateStates.size() >= kTalentSpecApplyMaxRequesterStates)
        {
            for (auto it = sTalentSpecApplyRateStates.begin(); it != sTalentSpecApplyRateStates.end();)
            {
                while (!it->second.requests.empty() && now - it->second.requests.front() >= kTalentSpecApplyRateWindow)
                    it->second.requests.pop_front();
                while (!it->second.recentTokens.empty() && now - it->second.recentTokens.front().second >= kTalentSpecApplyReplayTtl)
                    it->second.recentTokens.pop_front();

                if (it->second.requests.empty() && it->second.recentTokens.empty())
                    it = sTalentSpecApplyRateStates.erase(it);
                else
                    ++it;
            }
        }

        if (sTalentSpecApplyRateStates.size() >= kTalentSpecApplyMaxRequesterStates)
            return false;

        stateIt = sTalentSpecApplyRateStates.emplace(key, TalentSpecApplyRateState{}).first;
    }

    TalentSpecApplyRateState& state = stateIt->second;
    while (!state.requests.empty() && now - state.requests.front() >= kTalentSpecApplyRateWindow)
        state.requests.pop_front();

    if (state.requests.size() >= kTalentSpecApplyRateLimit)
        return false;

    state.requests.push_back(now);
    return true;
}

bool RegisterTalentSpecApplyToken(Player* requester, std::string const& token)
{
    if (!requester || !IsValidRequestToken(token))
        return false;

    std::chrono::steady_clock::time_point const now = std::chrono::steady_clock::now();
    std::string const key = requester->GetName();
    auto stateIt = sTalentSpecApplyRateStates.find(key);
    if (stateIt == sTalentSpecApplyRateStates.end())
        return false;

    TalentSpecApplyRateState& state = stateIt->second;
    while (!state.recentTokens.empty() && now - state.recentTokens.front().second >= kTalentSpecApplyReplayTtl)
        state.recentTokens.pop_front();

    for (auto const& entry : state.recentTokens)
        if (entry.first == token)
            return false;

    state.recentTokens.push_back({token, now});
    while (state.recentTokens.size() > kTalentSpecApplyMaxRecentTokens)
        state.recentTokens.pop_front();

    return true;
}

bool TryParseTalentSpecPointSummary(std::string const& summary, std::array<uint32, 3>& tabs)
{
    tabs = {0, 0, 0};

    std::size_t const firstDash = summary.find('-');
    if (firstDash == std::string::npos)
        return false;
    std::size_t const secondDash = summary.find('-', firstDash + 1);
    if (secondDash == std::string::npos || summary.find('-', secondDash + 1) != std::string::npos)
        return false;

    std::array<std::string, 3> const fields =
    {
        summary.substr(0, firstDash),
        summary.substr(firstDash + 1, secondDash - firstDash - 1),
        summary.substr(secondDash + 1)
    };

    for (std::size_t index = 0; index < fields.size(); ++index)
        if (!TryParseUint32Field(fields[index], 0, 255, tabs[index]))
            return false;

    return true;
}

bool FindTalentSpecEntry(Player* bot, uint32 specIndex, TalentSpecEntryData& selected)
{
    if (!bot || specIndex > 30)
        return false;

    std::vector<TalentSpecEntryData> const specs = BuildTalentSpecEntries(bot);
    for (TalentSpecEntryData const& entry : specs)
    {
        if (entry.index == specIndex)
        {
            selected = entry;
            return true;
        }
    }

    return false;
}

void RunTalentSpecApplyCommand(
    Player* requester,
    ChatMsg replyType,
    std::string const& botName,
    std::string const& requestToken,
    uint32 slot,
    uint32 specIndex)
{
    std::string const trimmedBotName = Trim(botName);
    std::string const token = Trim(requestToken);
    Player* const bot = FindBotByName(requester, trimmedBotName);
    std::string const effectiveBotName = bot ? bot->GetName() : trimmedBotName;

    std::string reason = "OK";
    std::array<uint32, 3> expectedTabs = {0, 0, 0};
    std::array<uint32, 3> actualTabs = {0, 0, 0};
    TalentSpecEntryData selected;

    PlayerbotAI* const botAI = bot ? GetBotAI(bot) : nullptr;

    if (!requester || !requester->GetSession())
        reason = "BAD_REQUEST";
    else if (!ConsumeTalentSpecApplyRateLimit(requester))
        reason = "RATE_LIMIT";
    else if (!RegisterTalentSpecApplyToken(requester, token))
        reason = "DUPLICATE";
    else if (!bot)
        reason = "NO_BOT";
    else if (!bot->GetSession() || !bot->IsInWorld())
        reason = "BOT_UNAVAILABLE";
    else if (!botAI)
        reason = "NO_AI";
    else if (!botAI->GetSecurity() ||
             !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
        reason = "FORBIDDEN";
    else if (slot < 1 || slot > 2)
        reason = "BAD_SLOT";
    else if (!FindTalentSpecEntry(bot, specIndex, selected))
        reason = "SPEC_NOT_FOUND";
    else if (selected.build.empty() || !TryParseTalentSpecPointSummary(selected.build, expectedTabs))
        reason = "SPEC_BUILD_UNAVAILABLE";
    else
    {
        uint8 const requestedSpec = static_cast<uint8>(slot - 1);

        if (slot == 2 && bot->GetSpecsCount() < 2)
        {
            if (bot->GetLevel() < sWorld->getIntConfig(CONFIG_MIN_DUALSPEC_LEVEL))
                reason = "DUAL_SPEC_LEVEL";
            else
            {
                bot->CastSpell(bot, 63680, true, nullptr, nullptr, bot->GetGUID());
                bot->CastSpell(bot, 63624, true, nullptr, nullptr, bot->GetGUID());
                if (bot->GetSpecsCount() < 2)
                    reason = "DUAL_SPEC_FAILED";
            }
        }

        if (reason == "OK")
        {
            if (bot->IsNonMeleeSpellCast(false))
                bot->InterruptNonMeleeSpells(false);

            bot->ActivateSpec(requestedSpec);
            if (bot->GetActiveSpec() != requestedSpec)
                reason = "SWITCH_FAILED";
        }

        if (reason == "OK")
        {
            auto* const customGlyphs = botAI->GetAiObjectContext()->GetValue<bool>("custom_glyphs");
            if (customGlyphs && customGlyphs->Get())
                customGlyphs->Set(false);

            PlayerbotFactory::InitTalentsBySpecNo(bot, static_cast<int>(specIndex), true);

            PlayerbotFactory factory(bot, bot->GetLevel());
            factory.InitGlyphs(false);

            actualTabs = BuildTalentTabPoints(bot);
            if (actualTabs != expectedTabs)
                reason = "VERIFY_FAILED";
            else
                botAI->ResetStrategies();
        }
    }

    if (bot && actualTabs == std::array<uint32, 3>{0, 0, 0})
        actualTabs = BuildTalentTabPoints(bot);

    std::string const status = reason == "OK" ? "OK" : "ERR";
    std::ostringstream payload;
    payload << token
        << kFieldSeparator << UrlEncodeField(effectiveBotName)
        << kFieldSeparator << status
        << kFieldSeparator << UrlEncodeField(reason)
        << kFieldSeparator << slot
        << kFieldSeparator << specIndex
        << kFieldSeparator << actualTabs[0]
        << kFieldSeparator << actualTabs[1]
        << kFieldSeparator << actualTabs[2];

    SendAddonPacket(requester, replyType, "TALENT_SPEC_APPLY_RESULT", payload.str());
}
// MB_TALENT_SPEC_APPLY_V1_END

// MB_GLYPH_EQUIP_V1_BEGIN
struct GlyphEquipRateState
{
    std::deque<std::chrono::steady_clock::time_point> requests;
    std::deque<std::pair<std::string, std::chrono::steady_clock::time_point>> recentTokens;
};

std::map<std::string, GlyphEquipRateState> sGlyphEquipRateStates;
std::size_t constexpr kGlyphEquipRateLimit = 4;
std::chrono::milliseconds constexpr kGlyphEquipRateWindow(2000);
std::chrono::seconds constexpr kGlyphEquipReplayTtl(10);
std::size_t constexpr kGlyphEquipMaxRecentTokens = 32;
std::size_t constexpr kGlyphEquipMaxRequesterStates = 512;

bool ConsumeGlyphEquipRateLimit(Player* requester)
{
    if (!requester)
        return false;

    auto const now = std::chrono::steady_clock::now();
    std::string const key = requester->GetGUID().ToString();
    auto stateIt = sGlyphEquipRateStates.find(key);
    if (stateIt == sGlyphEquipRateStates.end())
    {
        if (sGlyphEquipRateStates.size() >= kGlyphEquipMaxRequesterStates)
        {
            for (auto it = sGlyphEquipRateStates.begin(); it != sGlyphEquipRateStates.end();)
            {
                while (!it->second.requests.empty() && now - it->second.requests.front() >= kGlyphEquipRateWindow)
                    it->second.requests.pop_front();
                while (!it->second.recentTokens.empty() && now - it->second.recentTokens.front().second >= kGlyphEquipReplayTtl)
                    it->second.recentTokens.pop_front();

                if (it->second.requests.empty() && it->second.recentTokens.empty())
                    it = sGlyphEquipRateStates.erase(it);
                else
                    ++it;
            }
        }
        if (sGlyphEquipRateStates.size() >= kGlyphEquipMaxRequesterStates)
            return false;
        stateIt = sGlyphEquipRateStates.emplace(key, GlyphEquipRateState{}).first;
    }

    GlyphEquipRateState& state = stateIt->second;
    while (!state.requests.empty() && now - state.requests.front() >= kGlyphEquipRateWindow)
        state.requests.pop_front();
    if (state.requests.size() >= kGlyphEquipRateLimit)
        return false;

    state.requests.push_back(now);
    return true;
}

bool RegisterGlyphEquipToken(Player* requester, std::string const& token)
{
    if (!requester || token.empty())
        return false;

    auto const now = std::chrono::steady_clock::now();
    std::string const key = requester->GetGUID().ToString();
    auto stateIt = sGlyphEquipRateStates.find(key);
    if (stateIt == sGlyphEquipRateStates.end())
        return false;

    GlyphEquipRateState& state = stateIt->second;
    while (!state.recentTokens.empty() && now - state.recentTokens.front().second >= kGlyphEquipReplayTtl)
        state.recentTokens.pop_front();

    for (auto const& entry : state.recentTokens)
        if (entry.first == token)
            return false;

    state.recentTokens.emplace_back(token, now);
    while (state.recentTokens.size() > kGlyphEquipMaxRecentTokens)
        state.recentTokens.pop_front();
    return true;
}

struct BridgeGlyphInfo
{
    GlyphPropertiesEntry const* prop = nullptr;
    ItemTemplate const* proto = nullptr;
};

bool ResolveBridgeGlyph(uint32 itemId, BridgeGlyphInfo& out)
{
    out = BridgeGlyphInfo{};
    if (!itemId)
        return false;

    ItemTemplate const* const proto = sObjectMgr->GetItemTemplate(itemId);
    if (!proto || proto->Class != ITEM_CLASS_GLYPH)
        return false;

    for (uint32 i = 0; i < MAX_ITEM_PROTO_SPELLS; ++i)
    {
        uint32 const spellId = proto->Spells[i].SpellId;
        if (!spellId)
            continue;

        SpellInfo const* const spellInfo = sSpellMgr->GetSpellInfo(spellId);
        if (!spellInfo)
            continue;

        for (uint8 effectIndex = 0; effectIndex <= EFFECT_2; ++effectIndex)
        {
            if (spellInfo->Effects[effectIndex].Effect != SPELL_EFFECT_APPLY_GLYPH)
                continue;

            uint32 const glyphId = spellInfo->Effects[effectIndex].MiscValue;
            GlyphPropertiesEntry const* const prop = glyphId ? sGlyphPropertiesStore.LookupEntry(glyphId) : nullptr;
            if (prop)
            {
                out.prop = prop;
                out.proto = proto;
                return true;
            }
        }
    }
    return false;
}

void RunGlyphEquipCommand(
    Player* requester,
    ChatMsg replyType,
    std::string const& botName,
    std::string const& requestToken,
    std::array<uint32, 6> const& itemIds)
{
    std::string const trimmedBotName = Trim(botName);
    std::string const token = Trim(requestToken);
    Player* const bot = FindBotByName(requester, trimmedBotName);
    std::string const effectiveBotName = bot ? bot->GetName() : trimmedBotName;
    PlayerbotAI* const botAI = bot ? GetBotAI(bot) : nullptr;
    std::string reason = "OK";

    if (!requester || !requester->GetSession())
        reason = "BAD_REQUEST";
    else if (!ConsumeGlyphEquipRateLimit(requester))
        reason = "RATE_LIMIT";
    else if (!RegisterGlyphEquipToken(requester, token))
        reason = "DUPLICATE";
    else if (!bot)
        reason = "NO_BOT";
    else if (!bot->GetSession() || !bot->IsInWorld())
        reason = "BOT_UNAVAILABLE";
    else if (!botAI)
        reason = "NO_AI";
    else if (!botAI->GetSecurity() ||
             !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
        reason = "FORBIDDEN";
    else
    {
        std::array<BridgeGlyphInfo, 6> glyphs;
        std::unordered_set<uint32> seen;

        for (std::size_t i = 0; i < itemIds.size() && reason == "OK"; ++i)
        {
            uint32 const itemId = itemIds[i];
            if (!itemId || !seen.insert(itemId).second || !ResolveBridgeGlyph(itemId, glyphs[i]))
                reason = "BAD_GLYPH";
            else if ((glyphs[i].proto->AllowableClass & bot->getClassMask()) == 0)
                reason = "WRONG_CLASS";
        }

        if (reason == "OK")
        {
            bool used[6] = {false, false, false, false, false, false};

            for (BridgeGlyphInfo const& glyph : glyphs)
            {
                bool placed = false;
                for (uint8 slot = 0; slot < MAX_GLYPH_SLOT_INDEX; ++slot)
                {
                    if (used[slot])
                        continue;

                    uint32 const slotId = bot->GetGlyphSlot(slot);
                    GlyphSlotEntry const* const glyphSlot = sGlyphSlotStore.LookupEntry(slotId);
                    if (!glyphSlot || glyphSlot->TypeFlags != glyph.prop->TypeFlags)
                        continue;

                    uint32 const currentGlyph = bot->GetGlyph(slot);
                    if (currentGlyph)
                    {
                        if (GlyphPropertiesEntry const* const oldGlyph = sGlyphPropertiesStore.LookupEntry(currentGlyph))
                            bot->RemoveAurasDueToSpell(oldGlyph->SpellId);
                    }

                    bot->CastSpell(bot, glyph.prop->SpellId, true);
                    bot->SetGlyph(slot, glyph.prop->Id, true);
                    used[slot] = true;
                    placed = true;
                    break;
                }

                if (!placed)
                {
                    reason = "SOCKET_MISMATCH";
                    break;
                }
            }

            if (reason == "OK")
            {
                auto* const customGlyphs = botAI->GetAiObjectContext()->GetValue<bool>("custom_glyphs");
                if (!customGlyphs)
                    reason = "NO_CONTEXT";
                else
                {
                    customGlyphs->Set(true);
                    botAI->ResetStrategies();
                }
            }
        }
    }

    std::string const status = reason == "OK" ? "OK" : "ERR";
    std::ostringstream payload;
    payload << token
        << kFieldSeparator << UrlEncodeField(effectiveBotName)
        << kFieldSeparator << status
        << kFieldSeparator << UrlEncodeField(reason);
    for (uint32 itemId : itemIds)
        payload << kFieldSeparator << itemId;

    SendAddonPacket(requester, replyType, "GLYPH_EQUIP_RESULT", payload.str());
}
// MB_GLYPH_EQUIP_V1_END
// MB_QUEST_ABANDON_V1_BEGIN

struct QuestAbandonRateState
{
    std::deque<std::chrono::steady_clock::time_point> requests;
    std::deque<std::pair<std::string, std::chrono::steady_clock::time_point>> recentTokens;
};

std::map<std::string, QuestAbandonRateState> sQuestAbandonRateStates;

bool ConsumeQuestAbandonRateLimit(Player* requester)
{
    if (!requester)
        return false;

    std::chrono::steady_clock::time_point const now = std::chrono::steady_clock::now();
    std::string const key = requester->GetName();
    auto stateIt = sQuestAbandonRateStates.find(key);

    if (stateIt == sQuestAbandonRateStates.end())
    {
        if (sQuestAbandonRateStates.size() >= kQuestAbandonMaxRequesterStates)
        {
            for (auto it = sQuestAbandonRateStates.begin(); it != sQuestAbandonRateStates.end();)
            {
                while (!it->second.requests.empty() && now - it->second.requests.front() >= kQuestAbandonRateWindow)
                    it->second.requests.pop_front();
                while (!it->second.recentTokens.empty() && now - it->second.recentTokens.front().second >= kQuestAbandonReplayTtl)
                    it->second.recentTokens.pop_front();

                if (it->second.requests.empty() && it->second.recentTokens.empty())
                    it = sQuestAbandonRateStates.erase(it);
                else
                    ++it;
            }
        }

        if (sQuestAbandonRateStates.size() >= kQuestAbandonMaxRequesterStates)
            return false;
    }

    QuestAbandonRateState& state = sQuestAbandonRateStates[key];

    while (!state.requests.empty() && now - state.requests.front() >= kQuestAbandonRateWindow)
        state.requests.pop_front();

    if (state.requests.size() >= kQuestAbandonRateLimit)
        return false;

    state.requests.push_back(now);
    return true;
}

bool RegisterQuestAbandonToken(Player* requester, std::string const& token)
{
    if (!requester || !IsValidRequestToken(token))
        return false;

    std::chrono::steady_clock::time_point const now = std::chrono::steady_clock::now();
    std::string const key = requester->GetName();
    auto stateIt = sQuestAbandonRateStates.find(key);
    if (stateIt == sQuestAbandonRateStates.end())
        return false;

    QuestAbandonRateState& state = stateIt->second;

    while (!state.recentTokens.empty() && now - state.recentTokens.front().second >= kQuestAbandonReplayTtl)
        state.recentTokens.pop_front();

    for (auto const& entry : state.recentTokens)
        if (entry.first == token)
            return false;

    state.recentTokens.push_back({token, now});
    while (state.recentTokens.size() > kQuestAbandonMaxRecentTokens)
        state.recentTokens.pop_front();

    return true;
}

void RunQuestAbandonCommand(
    Player* requester,
    ChatMsg replyType,
    std::string const& requestToken,
    uint32 questId)
{
    std::string const token = Trim(requestToken);
    std::string reason = "OK";
    uint32 matched = 0;
    uint32 foundQuest = 0;
    uint32 abandoned = 0;

    if (!requester || !requester->GetSession() || !questId)
        reason = "BAD_REQUEST";
    else if (!ConsumeQuestAbandonRateLimit(requester))
        reason = "RATE_LIMIT";
    else if (!RegisterQuestAbandonToken(requester, token))
        reason = "DUPLICATE";
    else
    {
        Group* const group = requester->GetGroup();
        if (!group)
            reason = "NO_GROUP";
        else
        {
            uint32 authorized = 0;
            for (Player* const bot : GetBridgeVisibleBots(requester))
            {
                if (!bot || bot->GetGroup() != group)
                    continue;

                ++matched;
                PlayerbotAI* const botAI = GetBotAI(bot);
                if (!botAI || !botAI->GetSecurity() ||
                    !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
                    continue;

                ++authorized;
                if (!bot->GetSession() || !bot->IsInWorld())
                    continue;

                uint8 questSlot = MAX_QUEST_LOG_SIZE;
                for (uint8 slot = 0; slot < MAX_QUEST_LOG_SIZE; ++slot)
                {
                    if (bot->GetQuestSlotQuestId(slot) == questId)
                    {
                        questSlot = slot;
                        break;
                    }
                }

                if (questSlot >= MAX_QUEST_LOG_SIZE)
                    continue;

                ++foundQuest;
                WorldPacket packet(CMSG_QUESTLOG_REMOVE_QUEST, 1);
                packet << questSlot;

                WorldPackets::Quest::QuestLogRemoveQuest removeQuestPacket(std::move(packet));
                removeQuestPacket.Read();
                bot->GetSession()->HandleQuestLogRemoveQuest(removeQuestPacket);

                if (bot->GetQuestSlotQuestId(questSlot) != questId)
                    ++abandoned;
            }

            if (!matched)
                reason = "NO_BOTS";
            else if (!authorized)
                reason = "FORBIDDEN";
            else if (!foundQuest)
                reason = "NO_QUEST";
            else if (abandoned != foundQuest)
                reason = "FAILED";
        }
    }

    std::string const status = reason == "OK" ? "OK" : "ERR";
    std::ostringstream payload;
    payload << token
        << kFieldSeparator << questId
        << kFieldSeparator << status
        << kFieldSeparator << UrlEncodeField(reason)
        << kFieldSeparator << matched
        << kFieldSeparator << abandoned;

    SendAddonPacket(requester, replyType, "QUEST_ABANDON_RESULT", payload.str());
}
// MB_QUEST_ABANDON_V1_END
// MB_QUEST_ABANDON_TARGET_V1_BEGIN
void RunQuestAbandonTargetCommand(
    Player* requester,
    ChatMsg replyType,
    std::string const& botNameValue,
    std::string const& requestToken,
    uint32 questId)
{
    std::string const token = Trim(requestToken);
    std::string const requestedBotName = Trim(botNameValue);
    std::string effectiveBotName = requestedBotName;
    std::string reason = "OK";
    uint32 abandoned = 0;

    if (!requester || !requester->GetSession() ||
        !requester->IsInWorld() || requestedBotName.empty() || !questId)
    {
        reason = "BAD_REQUEST";
    }
    else if (!ConsumeQuestAbandonRateLimit(requester))
    {
        reason = "RATE_LIMIT";
    }
    else if (!RegisterQuestAbandonToken(requester, token))
    {
        reason = "DUPLICATE";
    }
    else
    {
        Player* const bot = FindBotByName(requester, requestedBotName);
        if (!bot)
        {
            reason = "NO_BOT";
        }
        else
        {
            effectiveBotName = bot->GetName();
            PlayerbotAI* const botAI = GetBotAI(bot);

            if (!botAI || !botAI->GetSecurity() ||
                !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
            {
                reason = "FORBIDDEN";
            }
            else if (!bot->GetSession() || !bot->IsInWorld())
            {
                reason = "NOT_READY";
            }
            else
            {
                uint8 questSlot = MAX_QUEST_LOG_SIZE;
                for (uint8 slot = 0; slot < MAX_QUEST_LOG_SIZE; ++slot)
                {
                    if (bot->GetQuestSlotQuestId(slot) == questId)
                    {
                        questSlot = slot;
                        break;
                    }
                }

                if (questSlot >= MAX_QUEST_LOG_SIZE)
                {
                    reason = "NO_QUEST";
                }
                else
                {
                    WorldPacket packet(CMSG_QUESTLOG_REMOVE_QUEST, 1);
                    packet << questSlot;

                    WorldPackets::Quest::QuestLogRemoveQuest removeQuestPacket(std::move(packet));
                    removeQuestPacket.Read();
                    bot->GetSession()->HandleQuestLogRemoveQuest(removeQuestPacket);

                    if (bot->GetQuestSlotQuestId(questSlot) != questId)
                        abandoned = 1;
                    else
                        reason = "FAILED";
                }
            }
        }
    }

    std::string const status = reason == "OK" ? "OK" : "ERR";
    std::ostringstream payload;
    payload << token
        << kFieldSeparator << UrlEncodeField(effectiveBotName)
        << kFieldSeparator << questId
        << kFieldSeparator << status
        << kFieldSeparator << UrlEncodeField(reason)
        << kFieldSeparator << abandoned;

    SendAddonPacket(requester, replyType, "QUEST_ABANDON_TARGET_RESULT", payload.str());
}
// MB_QUEST_ABANDON_TARGET_V1_END
struct GroupRollRateState
{
    std::deque<std::chrono::steady_clock::time_point> requests;
};

std::map<std::string, GroupRollRateState> sGroupRollRateStates;

bool ConsumeGroupRollRateLimit(Player* requester)
{
    if (!requester)
        return false;

    std::chrono::steady_clock::time_point const now = std::chrono::steady_clock::now();
    std::string const key = requester->GetName();
    GroupRollRateState& state = sGroupRollRateStates[key];

    while (!state.requests.empty() && now - state.requests.front() >= kGroupRollRateWindow)
        state.requests.pop_front();

    if (state.requests.size() >= kGroupRollRateLimit)
        return false;

    state.requests.push_back(now);

    if (sGroupRollRateStates.size() > 512)
    {
        for (auto it = sGroupRollRateStates.begin(); it != sGroupRollRateStates.end();)
        {
            while (!it->second.requests.empty() && now - it->second.requests.front() >= kGroupRollRateWindow)
                it->second.requests.pop_front();

            if (it->second.requests.empty() && it->first != key)
                it = sGroupRollRateStates.erase(it);
            else
                ++it;
        }
    }

    return true;
}

struct EnchantTradeRateState
{
    std::deque<std::chrono::steady_clock::time_point> requests;
};

std::map<std::string, EnchantTradeRateState> sEnchantTradeRateStates;

bool ConsumeEnchantTradeRateLimit(Player* requester)
{
    if (!requester)
        return false;

    std::chrono::steady_clock::time_point const now = std::chrono::steady_clock::now();
    std::string const key = requester->GetName();
    EnchantTradeRateState& state = sEnchantTradeRateStates[key];

    while (!state.requests.empty() && now - state.requests.front() >= kEnchantTradeRateWindow)
        state.requests.pop_front();

    if (state.requests.size() >= kEnchantTradeRateLimit)
        return false;

    state.requests.push_back(now);

    if (sEnchantTradeRateStates.size() > 512)
    {
        for (auto it = sEnchantTradeRateStates.begin(); it != sEnchantTradeRateStates.end();)
        {
            while (!it->second.requests.empty() && now - it->second.requests.front() >= kEnchantTradeRateWindow)
                it->second.requests.pop_front();

            if (it->second.requests.empty() && it->first != key)
                it = sEnchantTradeRateStates.erase(it);
            else
                ++it;
        }
    }

    return true;
}

void RunGroupRollCommand(Player* requester, ChatMsg replyType, std::string const& requestToken, std::string const& modeValue, std::string const& encodedItemLink)
{
    std::string const token = Trim(requestToken);
    std::string const mode = ToUpper(Trim(modeValue));
    std::string itemLink;
    std::string scope = "NONE";
    std::string reason = "OK";
    uint32 matched = 0;
    uint32 invoked = 0;

    if (!requester || !IsValidRequestToken(token) || (mode != "NORMAL" && mode != "ITEM"))
    {
        reason = "BAD_REQUEST";
    }
    else if (mode == "ITEM" &&
             (!TryUrlDecodeField(encodedItemLink, itemLink, kMaxGroupRollItemLinkLength, false) ||
              itemLink.find("|Hitem:") == std::string::npos))
    {
        reason = "BAD_ITEM";
    }
    else if (mode == "NORMAL" && !encodedItemLink.empty())
    {
        reason = "BAD_REQUEST";
    }
    else if (!ConsumeGroupRollRateLimit(requester))
    {
        reason = "RATE_LIMIT";
    }
    else
    {
        Group* const group = requester->GetGroup();
        if (!group)
        {
            reason = "NO_GROUP";
        }
        else
        {
            scope = group->isRaidGroup() ? "RAID" : "PARTY";
            for (Player* const bot : GetBridgeVisibleBots(requester))
            {
                if (!bot || bot->GetGroup() != group)
                    continue;

                ++matched;
                PlayerbotAI* const botAI = GetBotAI(bot);
                if (!botAI || !botAI->GetSecurity() ||
                    !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
                {
                    continue;
                }

                botAI->DoSpecificAction("roll", Event("roll", itemLink, requester), true);
                ++invoked;
            }

            if (!matched)
                reason = "NO_BOTS";
            else if (!invoked)
                reason = "FORBIDDEN";
        }
    }

    std::string const status = reason == "OK" ? "OK" : "ERR";
    std::ostringstream payload;
    payload << token
        << kFieldSeparator << status
        << kFieldSeparator << mode
        << kFieldSeparator << scope
        << kFieldSeparator << matched
        << kFieldSeparator << invoked
        << kFieldSeparator << UrlEncodeField(reason);

    SendAddonPacket(requester, replyType, "GROUP_ROLL_ACK", payload.str());
}

void RunInventoryItemMoveCommand(
    Player* requester,
    ChatMsg replyType,
    std::string const& botName,
    std::string const& requestToken,
    uint8 srcBag,
    uint8 srcSlot,
    uint32 srcItemId,
    uint32 srcCount,
    uint8 dstBag,
    uint8 dstSlot,
    uint32 dstItemId,
    uint32 dstCount)
{
    std::string const trimmedBotName = Trim(botName);
    std::string const token = Trim(requestToken);
    Player* const bot = FindAuthorizedLocalInventoryBot(requester, trimmedBotName);
    std::string const effectiveBotName = bot ? bot->GetName() : trimmedBotName;

    std::string reason;
    bool changed = false;

    if (!ConsumeInventoryItemMoveRateLimit(requester))
        reason = "RATE_LIMIT";
    else if (!bot)
        reason = "NO_BOT";
    else
    {
        PlayerbotAI* const botAI = GetBotAI(bot);
        if (!botAI || !botAI->GetSecurity() ||
            !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
            reason = "FORBIDDEN";
        else if (!RegisterInventoryItemMoveToken(requester, token))
            reason = "DUPLICATE";
        else if (!requester || !requester->GetSession())
            reason = "NO_REQUESTER_SESSION";
        else if (!bot->GetSession())
            reason = "NO_BOT_SESSION";
        else if (!bot->IsInWorld())
            reason = "BOT_NOT_IN_WORLD";
        else if (!bot->IsAlive())
            reason = "BOT_DEAD";
        else if (!IsInventoryItemMovePositionAllowed(bot, srcBag, srcSlot) ||
            !IsInventoryItemMovePositionAllowed(bot, dstBag, dstSlot))
            reason = "BAD_POSITION";
        else if (srcBag == dstBag && srcSlot == dstSlot)
            reason = "SAME_POSITION";
        else
        {
            InventoryItemMovePositionState const beforeSource = ReadInventoryItemMovePositionState(bot, srcBag, srcSlot);
            InventoryItemMovePositionState const beforeDestination = ReadInventoryItemMovePositionState(bot, dstBag, dstSlot);

            if (!InventoryItemMoveStateMatchesExpected(beforeSource, srcItemId, srcCount))
                reason = "SOURCE_STALE";
            else if (!InventoryItemMoveStateMatchesExpected(beforeDestination, dstItemId, dstCount))
                reason = "DEST_STALE";
            else
            {
                Item* const sourceItem = bot->GetItemByPos(srcBag, srcSlot);
                Item* const destinationItem = bot->GetItemByPos(dstBag, dstSlot);
                bool mergeExpected = false;
                uint32 mergedCount = 0;

                if (!sourceItem)
                    reason = "SOURCE_STALE";
                else
                {
                    if (destinationItem && !sourceItem->IsBag() && !destinationItem->IsBag())
                    {
                        ItemPosCountVec mergeDestination;
                        InventoryResult const mergeResult =
                            bot->CanStoreItem(dstBag, dstSlot, mergeDestination, sourceItem, false);
                        if (mergeResult == EQUIP_ERR_OK)
                        {
                            uint64 const combinedCount = static_cast<uint64>(beforeSource.count) +
                                static_cast<uint64>(beforeDestination.count);
                            uint32 const maxStackCount = sourceItem->GetMaxStackCount();
                            if (combinedCount > static_cast<uint64>(maxStackCount))
                                reason = "PARTIAL_STACK_UNSUPPORTED";
                            else
                            {
                                mergeExpected = true;
                                mergedCount = static_cast<uint32>(combinedCount);
                            }
                        }
                    }

                    if (reason.empty())
                    {
                        uint16 const sourcePosition = (static_cast<uint16>(srcBag) << 8) | srcSlot;
                        uint16 const destinationPosition = (static_cast<uint16>(dstBag) << 8) | dstSlot;
                        bot->SwapItem(sourcePosition, destinationPosition);

                        InventoryItemMovePositionState const afterSource =
                            ReadInventoryItemMovePositionState(bot, srcBag, srcSlot);
                        InventoryItemMovePositionState const afterDestination =
                            ReadInventoryItemMovePositionState(bot, dstBag, dstSlot);

                        bool postconditionSatisfied = false;
                        if (!beforeDestination.present)
                        {
                            postconditionSatisfied =
                                InventoryItemMoveStateMatchesExpected(afterSource, 0, 0) &&
                                InventoryItemMoveStatesEqual(afterDestination, beforeSource);
                        }
                        else if (mergeExpected)
                        {
                            postconditionSatisfied =
                                InventoryItemMoveStateMatchesExpected(afterSource, 0, 0) &&
                                InventoryItemMoveStateMatchesExpected(
                                    afterDestination, beforeSource.itemId, mergedCount);
                        }
                        else
                        {
                            postconditionSatisfied =
                                InventoryItemMoveStatesEqual(afterSource, beforeDestination) &&
                                InventoryItemMoveStatesEqual(afterDestination, beforeSource);
                        }

                        changed = postconditionSatisfied;
                        reason = changed ? "OK" : "POSTCONDITION_FAILED";
                    }
                }
            }
        }
    }

    if (reason.empty())
        reason = "FAILED";

    std::ostringstream payload;
    payload << UrlEncodeField(effectiveBotName)
        << kFieldSeparator << token
        << kFieldSeparator << (changed ? "OK" : "ERR")
        << kFieldSeparator << UrlEncodeField(reason)
        << kFieldSeparator << static_cast<uint32>(srcBag)
        << kFieldSeparator << static_cast<uint32>(srcSlot)
        << kFieldSeparator << static_cast<uint32>(dstBag)
        << kFieldSeparator << static_cast<uint32>(dstSlot);

    SendAddonPacket(requester, replyType, "INVENTORY_ITEM_MOVE", payload.str());
}

void RunInventoryItemDepositExactCommand(
    Player* requester,
    ChatMsg replyType,
    std::string const& botName,
    std::string const& requestToken,
    std::string const& actionValue,
    uint8 srcBag,
    uint8 srcSlot,
    uint32 srcItemId,
    uint32 srcCount)
{
    std::string const trimmedBotName = Trim(botName);
    std::string const token = Trim(requestToken);
    std::string const action = ToUpper(Trim(actionValue));
    Player* const bot = FindAuthorizedLocalInventoryBot(requester, trimmedBotName);
    std::string const effectiveBotName = bot ? bot->GetName() : trimmedBotName;

    std::string reason;
    uint32 moved = 0;

    if (!ConsumeInventoryItemDepositExactRateLimit(requester))
        reason = "RATE_LIMIT";
    else if (!bot)
        reason = "NO_BOT";
    else
    {
        PlayerbotAI* const botAI = GetBotAI(bot);
        if (!botAI || !botAI->GetSecurity() ||
            !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
            reason = "FORBIDDEN";
        else if (!RegisterInventoryItemDepositExactToken(requester, token))
            reason = "DUPLICATE";
        else if (!requester || !requester->GetSession())
            reason = "NO_REQUESTER_SESSION";
        else if (!bot->GetSession())
            reason = "NO_BOT_SESSION";
        else if (!bot->IsInWorld())
            reason = "BOT_NOT_IN_WORLD";
        else if (!bot->IsAlive())
            reason = "BOT_DEAD";
        else if (action != "BANK_DEPOSIT" && action != "GBANK_DEPOSIT")
            reason = "BAD_ACTION";
        else if (!IsInventoryItemEquipSourcePositionAllowed(bot, srcBag, srcSlot))
            reason = "BAD_POSITION";
        else
        {
            InventoryItemMovePositionState const sourceState =
                ReadInventoryItemMovePositionState(bot, srcBag, srcSlot);

            if (!InventoryItemMoveStateMatchesExpected(sourceState, srcItemId, srcCount))
                reason = "SOURCE_STALE";
            else
            {
                Item* const sourceItem = bot->GetItemByPos(srcBag, srcSlot);
                if (!sourceItem)
                    reason = "SOURCE_STALE";
                else if (action == "BANK_DEPOSIT")
                {
                    if (!FindNearbyNpcWithFlag(bot, UNIT_NPC_FLAG_BANKER))
                        reason = "BANKER_NOT_FOUND";
                    else
                    {
                        ItemPosCountVec dest;
                        InventoryResult const bankResult =
                            bot->CanBankItem(NULL_BAG, NULL_SLOT, dest, sourceItem, false);
                        if (bankResult != EQUIP_ERR_OK)
                            reason = "BANK_FULL";
                        else
                        {
                            ObjectGuid const sourceGuid = sourceItem->GetGUID();
                            bot->RemoveItem(srcBag, srcSlot, true);
                            bot->BankItem(dest, sourceItem, true);

                            Item* const remaining = bot->GetItemByPos(srcBag, srcSlot);
                            if (remaining && remaining->GetGUID() == sourceGuid)
                                reason = "POSTCONDITION_FAILED";
                            else
                                moved = srcCount;
                        }
                    }
                }
                else
                {
                    if (!bot->GetGuildId())
                        reason = "BOT_NOT_IN_GUILD";
                    else if (requester->GetGuildId() != bot->GetGuildId())
                        reason = "NOT_IN_SAME_GUILD";
                    else
                    {
                        Guild* const guild = sGuildMgr->GetGuildById(bot->GetGuildId());
                        if (!guild)
                            reason = "BOT_NOT_IN_GUILD";
                        else if (!FindNearbyGuildBank(bot))
                            reason = "GUILD_BANK_NOT_FOUND";
                        else
                        {
                            ObjectGuid const sourceGuid = sourceItem->GetGUID();
                            bool hasAuthorizedTab = false;
                            if (TryDepositGuildBankStack(
                                    guild, requester, bot, srcBag, srcSlot, sourceGuid, hasAuthorizedTab))
                                moved = srcCount;
                            else
                                reason = hasAuthorizedTab ? "GUILD_BANK_FULL" : "NO_GUILD_BANK_RIGHTS";
                        }
                    }
                }
            }
        }
    }

    bool const ok = moved == srcCount && moved > 0;
    if (ok)
        reason = "OK";
    else if (reason.empty())
        reason = "FAILED";

    std::ostringstream payload;
    payload << UrlEncodeField(effectiveBotName)
        << kFieldSeparator << token
        << kFieldSeparator << (ok ? "OK" : "ERR")
        << kFieldSeparator << UrlEncodeField(reason)
        << kFieldSeparator << action
        << kFieldSeparator << static_cast<uint32>(srcBag)
        << kFieldSeparator << static_cast<uint32>(srcSlot)
        << kFieldSeparator << srcItemId
        << kFieldSeparator << srcCount
        << kFieldSeparator << moved;

    SendAddonPacket(requester, replyType, "ITEM_DEPOSIT_EXACT", payload.str());
}

void RunInventoryItemTradeCommand(
    Player* requester,
    ChatMsg replyType,
    std::string const& botName,
    std::string const& requestToken,
    uint8 srcBag,
    uint8 srcSlot,
    uint32 srcItemId,
    uint32 srcCount,
    std::string const& expectedGuid)
{
    std::string const trimmedBotName = Trim(botName);
    std::string const token = Trim(requestToken);
    Player* const bot = FindAuthorizedLocalInventoryBot(requester, trimmedBotName);
    std::string const effectiveBotName = bot ? bot->GetName() : trimmedBotName;

    std::string reason;
    bool added = false;
    uint8 tradeSlot = 255;

    if (!ConsumeInventoryItemTradeRateLimit(requester))
        reason = "RATE_LIMIT";
    else if (!bot)
        reason = "NO_BOT";
    else
    {
        PlayerbotAI* const botAI = GetBotAI(bot);
        if (!botAI || !botAI->GetSecurity() ||
            !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
            reason = "FORBIDDEN";
        else if (!RegisterInventoryItemTradeToken(requester, token))
            reason = "DUPLICATE";
        else if (!requester || !requester->GetSession())
            reason = "NO_REQUESTER_SESSION";
        else if (!bot->GetSession())
            reason = "NO_BOT_SESSION";
        else if (!bot->IsInWorld())
            reason = "BOT_NOT_IN_WORLD";
        else if (!bot->IsAlive())
            reason = "BOT_DEAD";
        else if (!IsInventoryItemMovePositionAllowed(bot, srcBag, srcSlot))
            reason = "BAD_POSITION";
        else
        {
            InventoryItemMovePositionState const sourceState =
                ReadInventoryItemMovePositionState(bot, srcBag, srcSlot);

            if (!InventoryItemMoveStateMatchesExpected(sourceState, srcItemId, srcCount) ||
                std::to_string(sourceState.guidCounter) != expectedGuid)
                reason = "SOURCE_STALE";
            else
            {
                Item* const sourceItem = bot->GetItemByPos(srcBag, srcSlot);
                TradeData* const botTrade = bot->GetTradeData();
                TradeData* const requesterTrade = requester->GetTradeData();

                // Soulbound gear goes in the "will not be traded" slot, where the requester can enchant it.
                bool const enchantOnly = sourceItem && sourceItem->IsSoulBound() &&
                    (sourceItem->GetTemplate()->Class == ITEM_CLASS_WEAPON ||
                    sourceItem->GetTemplate()->Class == ITEM_CLASS_ARMOR) &&
                    (!sourceItem->CanBeTraded(false, true) || sourceItem->IsBindedNotWith(requester));

                if (!sourceItem)
                    reason = "SOURCE_STALE";
                else if (!botTrade || !requesterTrade)
                    reason = "NO_TRADE";
                else if (botTrade->GetTrader() != requester || requesterTrade->GetTrader() != bot)
                    reason = "WRONG_TRADER";
                else if (botTrade->HasItem(sourceItem->GetGUID()))
                    reason = "ALREADY_IN_TRADE";
                else if (!enchantOnly && !sourceItem->CanBeTraded(false, true))
                    reason = "NOT_TRADABLE";
                else if (!enchantOnly && sourceItem->IsBindedNotWith(requester))
                    reason = "WRONG_BINDING";
                else
                {
                    uint8 const firstSlot = enchantOnly ? TRADE_SLOT_NONTRADED : 0;
                    uint8 const endSlot = enchantOnly ? TRADE_SLOT_COUNT : TRADE_SLOT_TRADED_COUNT;
                    for (uint8 candidate = firstSlot; candidate < endSlot; ++candidate)
                    {
                        if (!botTrade->GetItem(TradeSlots(candidate)))
                        {
                            tradeSlot = candidate;
                            break;
                        }
                    }

                    if (tradeSlot >= endSlot)
                        reason = "TRADE_FULL";
                    else
                    {
                        ObjectGuid const sourceGuid = sourceItem->GetGUID();

                        WorldPacket packet(CMSG_SET_TRADE_ITEM, 3);
                        packet << tradeSlot << srcBag << srcSlot;
                        bot->GetSession()->HandleSetTradeItemOpcode(packet);

                        TradeData* const updatedBotTrade = bot->GetTradeData();
                        Item* const tradedItem = updatedBotTrade &&
                            updatedBotTrade->GetTrader() == requester ?
                            updatedBotTrade->GetItem(TradeSlots(tradeSlot)) : nullptr;

                        added = tradedItem && tradedItem->GetGUID() == sourceGuid &&
                            tradedItem->GetCount() == srcCount;
                        reason = added ? "OK" : "TRADE_REJECTED";
                    }
                }
            }
        }
    }

    if (reason.empty())
        reason = "FAILED";

    std::ostringstream payload;
    payload << UrlEncodeField(effectiveBotName)
        << kFieldSeparator << token
        << kFieldSeparator << (added ? "OK" : "ERR")
        << kFieldSeparator << UrlEncodeField(reason)
        << kFieldSeparator << static_cast<uint32>(srcBag)
        << kFieldSeparator << static_cast<uint32>(srcSlot)
        << kFieldSeparator << srcItemId
        << kFieldSeparator << srcCount
        << kFieldSeparator << static_cast<uint32>(tradeSlot);

    SendAddonPacket(requester, replyType, "INVENTORY_ITEM_TRADE", payload.str());
}

void RunInventoryItemEquipCommand(
    Player* requester,
    ChatMsg replyType,
    std::string const& botName,
    std::string const& requestToken,
    uint8 srcBag,
    uint8 srcSlot,
    uint32 srcItemId,
    uint32 srcCount)
{
    std::string const trimmedBotName = Trim(botName);
    std::string const token = Trim(requestToken);
    Player* const bot = FindAuthorizedLocalInventoryBot(requester, trimmedBotName);
    std::string const effectiveBotName = bot ? bot->GetName() : trimmedBotName;

    std::string reason;
    bool equipped = false;
    uint8 dstSlot = NULL_SLOT;

    if (!ConsumeInventoryItemEquipRateLimit(requester))
        reason = "RATE_LIMIT";
    else if (!bot)
        reason = "NO_BOT";
    else
    {
        PlayerbotAI* const botAI = GetBotAI(bot);
        if (!botAI || !botAI->GetSecurity() ||
            !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
            reason = "FORBIDDEN";
        else if (!RegisterInventoryItemEquipToken(requester, token))
            reason = "DUPLICATE";
        else if (!requester || !requester->GetSession())
            reason = "NO_REQUESTER_SESSION";
        else if (!bot->GetSession())
            reason = "NO_BOT_SESSION";
        else if (!bot->IsInWorld())
            reason = "BOT_NOT_IN_WORLD";
        else if (!bot->IsAlive())
            reason = "BOT_DEAD";
        else if (!IsInventoryItemEquipSourcePositionAllowed(bot, srcBag, srcSlot))
            reason = "BAD_POSITION";
        else
        {
            InventoryItemMovePositionState const sourceState = ReadInventoryItemMovePositionState(bot, srcBag, srcSlot);
            if (!InventoryItemMoveStateMatchesExpected(sourceState, srcItemId, srcCount))
                reason = "SOURCE_STALE";
            else
            {
                Item* const sourceItem = bot->GetItemByPos(srcBag, srcSlot);
                ItemTemplate const* const itemTemplate = sourceItem ? sourceItem->GetTemplate() : nullptr;
                if (!sourceItem || !itemTemplate)
                    reason = "SOURCE_STALE";
                else if (sourceItem->IsBag() || itemTemplate->InventoryType == INVTYPE_AMMO)
                    reason = "UNSUPPORTED_ITEM";
                else
                {
                    ObjectGuid const sourceGuid = sourceItem->GetGUID();

                    WorldPacket packet(CMSG_AUTOEQUIP_ITEM, 2);
                    packet << srcBag << srcSlot;

                    WorldPackets::Item::AutoEquipItem nicePacket(std::move(packet));
                    nicePacket.Read();
                    bot->GetSession()->HandleAutoEquipItemOpcode(nicePacket);

                    Item* const equippedItem = bot->GetItemByGuid(sourceGuid);
                    if (equippedItem &&
                        equippedItem->GetBagSlot() == INVENTORY_SLOT_BAG_0 &&
                        equippedItem->GetSlot() >= EQUIPMENT_SLOT_START &&
                        equippedItem->GetSlot() < EQUIPMENT_SLOT_END)
                    {
                        equipped = true;
                        dstSlot = equippedItem->GetSlot();
                        reason = "OK";
                    }
                    else
                        reason = "FAILED";
                }
            }
        }
    }

    if (reason.empty())
        reason = "FAILED";

    std::ostringstream payload;
    payload << UrlEncodeField(effectiveBotName)
        << kFieldSeparator << token
        << kFieldSeparator << (equipped ? "OK" : "ERR")
        << kFieldSeparator << UrlEncodeField(reason)
        << kFieldSeparator << static_cast<uint32>(srcBag)
        << kFieldSeparator << static_cast<uint32>(srcSlot)
        << kFieldSeparator << static_cast<uint32>(dstSlot);

    SendAddonPacket(requester, replyType, "INVENTORY_ITEM_EQUIP", payload.str());
}

void RunInventoryItemUnequipCommand(
    Player* requester,
    ChatMsg replyType,
    std::string const& botName,
    std::string const& requestToken,
    uint8 srcSlot,
    uint32 srcItemId)
{
    std::string const trimmedBotName = Trim(botName);
    std::string const token = Trim(requestToken);
    Player* const bot = FindAuthorizedLocalInventoryBot(requester, trimmedBotName);
    std::string const effectiveBotName = bot ? bot->GetName() : trimmedBotName;

    std::string reason;
    bool unequipped = false;

    if (!ConsumeInventoryItemUnequipRateLimit(requester))
        reason = "RATE_LIMIT";
    else if (!bot)
        reason = "NO_BOT";
    else
    {
        PlayerbotAI* const botAI = GetBotAI(bot);
        if (!botAI || !botAI->GetSecurity() ||
            !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
            reason = "FORBIDDEN";
        else if (!RegisterInventoryItemUnequipToken(requester, token))
            reason = "DUPLICATE";
        else if (!requester || !requester->GetSession())
            reason = "NO_REQUESTER_SESSION";
        else if (!bot->GetSession())
            reason = "NO_BOT_SESSION";
        else if (!bot->IsInWorld())
            reason = "BOT_NOT_IN_WORLD";
        else if (!bot->IsAlive())
            reason = "BOT_DEAD";
        else if (srcSlot >= EQUIPMENT_SLOT_END)
            reason = "BAD_POSITION";
        else
        {
            Item* const sourceItem = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, srcSlot);
            if (!sourceItem || sourceItem->GetEntry() != srcItemId)
                reason = "SOURCE_STALE";
            else
            {
                uint16 const sourcePos = sourceItem->GetPos();
                InventoryResult const unequipResult = bot->CanUnequipItem(sourcePos, true);
                if (unequipResult != EQUIP_ERR_OK)
                    reason = "UNEQUIP_DENIED";
                else
                {
                    ItemPosCountVec destination;
                    InventoryResult const storeResult = bot->CanStoreItem(NULL_BAG, NULL_SLOT, destination, sourceItem, false);
                    if (storeResult != EQUIP_ERR_OK)
                        reason = "NO_STORAGE";
                    else
                    {
                        ObjectGuid const sourceGuid = sourceItem->GetGUID();

                        WorldPacket packet(CMSG_AUTOSTORE_BAG_ITEM, 3);
                        packet << uint8(INVENTORY_SLOT_BAG_0) << srcSlot << uint8(NULL_BAG);

                        WorldPackets::Item::AutoStoreBagItem nicePacket(std::move(packet));
                        nicePacket.Read();
                        bot->GetSession()->HandleAutoStoreBagItemOpcode(nicePacket);

                        Item* const storedItem = bot->GetItemByGuid(sourceGuid);
                        if (storedItem &&
                            !bot->IsEquipmentPos(storedItem->GetPos()) &&
                            IsInventoryItemUnequipDestinationPositionAllowed(bot, storedItem->GetBagSlot(), storedItem->GetSlot()))
                        {
                            unequipped = true;
                            reason = "OK";
                        }
                        else
                            reason = "FAILED";
                    }
                }
            }
        }
    }

    if (reason.empty())
        reason = "FAILED";

    std::ostringstream payload;
    payload << UrlEncodeField(effectiveBotName)
        << kFieldSeparator << token
        << kFieldSeparator << (unequipped ? "OK" : "ERR")
        << kFieldSeparator << UrlEncodeField(reason)
        << kFieldSeparator << static_cast<uint32>(srcSlot)
        << kFieldSeparator << srcItemId;

    SendAddonPacket(requester, replyType, "INVENTORY_ITEM_UNEQUIP", payload.str());
}

// MB_ITEM_DESTROY_V1_BEGIN
void RunInventoryItemDestroyCommand(
    Player* requester,
    ChatMsg replyType,
    std::string const& botName,
    std::string const& requestToken,
    uint8 srcBag,
    uint8 srcSlot,
    uint32 srcItemId,
    uint32 srcCount)
{
    std::string const trimmedBotName = Trim(botName);
    std::string const token = Trim(requestToken);
    Player* const bot = FindAuthorizedLocalInventoryBot(requester, trimmedBotName);
    std::string const effectiveBotName = bot ? bot->GetName() : trimmedBotName;

    std::string reason;
    bool destroyed = false;

    if (!ConsumeInventoryItemDestroyRateLimit(requester))
        reason = "RATE_LIMIT";
    else if (!bot)
        reason = "NO_BOT";
    else
    {
        PlayerbotAI* const botAI = GetBotAI(bot);
        if (!botAI || !botAI->GetSecurity() ||
            !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
            reason = "FORBIDDEN";
        else if (!RegisterInventoryItemDestroyToken(requester, token))
            reason = "DUPLICATE";
        else if (!requester || !requester->GetSession())
            reason = "NO_REQUESTER_SESSION";
        else if (!bot->GetSession())
            reason = "NO_BOT_SESSION";
        else if (!bot->IsInWorld())
            reason = "BOT_NOT_IN_WORLD";
        else if (!bot->IsAlive())
            reason = "BOT_DEAD";
        else if (!IsInventoryItemMovePositionAllowed(bot, srcBag, srcSlot))
            reason = "BAD_POSITION";
        else
        {
            InventoryItemMovePositionState const sourceState =
                ReadInventoryItemMovePositionState(bot, srcBag, srcSlot);

            if (!InventoryItemMoveStateMatchesExpected(sourceState, srcItemId, srcCount))
                reason = "SOURCE_STALE";
            else
            {
                Item* const sourceItem = bot->GetItemByPos(srcBag, srcSlot);
                ItemTemplate const* const itemTemplate = sourceItem ? sourceItem->GetTemplate() : nullptr;
                if (!sourceItem || !itemTemplate)
                    reason = "SOURCE_STALE";
                else if (sourceItem->IsNotEmptyBag())
                    reason = "NONEMPTY_BAG";
                else if (itemTemplate->HasFlag(ITEM_FLAG_NO_USER_DESTROY))
                    reason = "NO_USER_DESTROY";
                else
                {
                    ObjectGuid const sourceGuid = sourceItem->GetGUID();

                    WorldPacket packet(CMSG_DESTROYITEM, 6);
                    packet << srcBag << srcSlot
                           << uint8(0) << uint8(0) << uint8(0) << uint8(0);

                    WorldPackets::Item::DestroyItem destroyPacket(std::move(packet));
                    destroyPacket.Read();
                    bot->GetSession()->HandleDestroyItemOpcode(destroyPacket);

                    destroyed = bot->GetItemByGuid(sourceGuid) == nullptr;
                    reason = destroyed ? "OK" : "FAILED";
                }
            }
        }
    }

    if (reason.empty())
        reason = "FAILED";

    std::ostringstream payload;
    payload << UrlEncodeField(effectiveBotName)
        << kFieldSeparator << token
        << kFieldSeparator << (destroyed ? "OK" : "ERR")
        << kFieldSeparator << UrlEncodeField(reason)
        << kFieldSeparator << static_cast<uint32>(srcBag)
        << kFieldSeparator << static_cast<uint32>(srcSlot)
        << kFieldSeparator << srcItemId;

    SendAddonPacket(requester, replyType, "INVENTORY_ITEM_DESTROY", payload.str());
}
// MB_ITEM_DESTROY_V1_END
// MB_ITEM_USE_V1_BEGIN
// Design inspired by the Jellypowered bridge contribution.
void RunInventoryItemUseCommand(
    Player* requester,
    ChatMsg replyType,
    std::string const& botName,
    std::string const& requestToken,
    uint8 srcBag,
    uint8 srcSlot,
    uint32 srcItemId,
    uint32 srcCount)
{
    std::string const trimmedBotName = Trim(botName);
    std::string const token = Trim(requestToken);
    Player* const bot = FindAuthorizedLocalInventoryBot(requester, trimmedBotName);
    std::string const effectiveBotName = bot ? bot->GetName() : trimmedBotName;

    std::string reason;
    bool used = false;

    if (!ConsumeInventoryItemUseRateLimit(requester))
        reason = "RATE_LIMIT";
    else if (!bot)
        reason = "NO_BOT";
    else
    {
        PlayerbotAI* const botAI = GetBotAI(bot);
        if (!botAI || !botAI->GetSecurity() ||
            !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
            reason = "FORBIDDEN";
        else if (!RegisterInventoryItemUseToken(requester, token))
            reason = "DUPLICATE";
        else if (!requester || !requester->GetSession())
            reason = "NO_REQUESTER_SESSION";
        else if (!bot->GetSession())
            reason = "NO_BOT_SESSION";
        else if (!bot->IsInWorld())
            reason = "BOT_NOT_IN_WORLD";
        else if (!bot->IsAlive())
            reason = "BOT_DEAD";
        else if (!IsInventoryItemEquipSourcePositionAllowed(bot, srcBag, srcSlot))
            reason = "BAD_POSITION";
        else
        {
            InventoryItemMovePositionState const sourceState =
                ReadInventoryItemMovePositionState(bot, srcBag, srcSlot);

            if (!InventoryItemMoveStateMatchesExpected(sourceState, srcItemId, srcCount))
                reason = "SOURCE_STALE";
            else
            {
                Item* const sourceItem = bot->GetItemByPos(srcBag, srcSlot);
                ItemTemplate const* const itemTemplate = sourceItem ? sourceItem->GetTemplate() : nullptr;
                if (!sourceItem || !itemTemplate)
                    reason = "SOURCE_STALE";
                else if (sourceItem->IsBag())
                    reason = "UNSUPPORTED_ITEM";
                else
                {
                    InventoryResult const canUse = bot->CanUseItem(sourceItem);
                    if (canUse != EQUIP_ERR_OK)
                        reason = "CANNOT_USE";
                    else if (bot->IsNonMeleeSpellCast(false))
                        reason = "CAST_BUSY";
                    else if (itemTemplate->Class == ITEM_CLASS_GEM)
                        reason = "TARGET_REQUIRED";
                    else if (itemTemplate->StartQuest && sObjectMgr->GetQuestTemplate(itemTemplate->StartQuest))
                    {
                        uint32 const questId = itemTemplate->StartQuest;
                        QuestStatus const beforeStatus = bot->GetQuestStatus(questId);

                        WorldPacket packet(CMSG_QUESTGIVER_ACCEPT_QUEST, 8 + 4 + 4);
                        packet << sourceItem->GetGUID();
                        packet << questId;
                        packet << uint32(0);
                        bot->GetSession()->HandleQuestgiverAcceptQuestOpcode(packet);

                        QuestStatus const afterStatus = bot->GetQuestStatus(questId);
                        used = beforeStatus == QUEST_STATUS_NONE && afterStatus != QUEST_STATUS_NONE;
                        reason = used ? "OK" : "QUEST_NOT_ACCEPTED";
                    }
                    else
                    {
                        uint32 spellId = 0;
                        for (uint8 i = 0; i < MAX_ITEM_PROTO_SPELLS; ++i)
                        {
                            if (itemTemplate->Spells[i].SpellId > 0 &&
                                itemTemplate->Spells[i].SpellTrigger == ITEM_SPELLTRIGGER_ON_USE)
                            {
                                spellId = itemTemplate->Spells[i].SpellId;
                                break;
                            }
                        }

                        if (!spellId)
                            reason = "NOT_USABLE";
                        else
                        {
                            SpellInfo const* const spellInfo = sSpellMgr->GetSpellInfo(spellId);
                            if (!spellInfo)
                                reason = "NOT_USABLE";
                            else if (spellInfo->Targets &
                                (TARGET_FLAG_ITEM | TARGET_FLAG_GAMEOBJECT | TARGET_FLAG_TRADE_ITEM))
                                reason = "TARGET_REQUIRED";
                            else if (!botAI->CanCastSpell(spellId, bot, false, nullptr, sourceItem))
                                reason = "CAST_FAILED";
                            else
                            {
                                bot->ClearUnitState(UNIT_STATE_CHASE);
                                bot->ClearUnitState(UNIT_STATE_FOLLOW);

                                if (bot->isMoving())
                                {
                                    bot->StopMoving();
                                    reason = "MOVING";
                                }
                                else
                                {
                                    ObjectGuid const sourceGuid = sourceItem->GetGUID();
                                    uint32 const beforeCount = sourceItem->GetCount();
                                    bool const hadCooldown = bot->GetSpellHistory()->HasCooldown(spellId, 0, true);

                                    uint32 const targetMask =
                                        (spellInfo->Targets & TARGET_FLAG_UNIT) ? TARGET_FLAG_UNIT : TARGET_FLAG_NONE;

                                    WorldPacket packet(CMSG_USE_ITEM);
                                    packet << srcBag << srcSlot << uint8(1) << spellId
                                           << sourceGuid << uint32(0) << uint8(0);
                                    packet << targetMask;
                                    if (targetMask & TARGET_FLAG_UNIT)
                                        packet << bot->GetPackGUID();
                                    bot->GetSession()->HandleUseItemOpcode(packet);

                                    Item* const sourceAfter = bot->GetItemByGuid(sourceGuid);
                                    bool const consumed = !sourceAfter || sourceAfter->GetCount() < beforeCount;
                                    bool const cooldownStarted = !hadCooldown && bot->GetSpellHistory()->HasCooldown(spellId, 0, true);
                                    bool const castStarted = bot->IsNonMeleeSpellCast(false);
                                    used = consumed || cooldownStarted || castStarted;
                                    reason = used ? "OK" : "CAST_FAILED";
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    if (reason.empty())
        reason = "FAILED";

    std::ostringstream payload;
    payload << UrlEncodeField(effectiveBotName)
        << kFieldSeparator << token
        << kFieldSeparator << (used ? "OK" : "ERR")
        << kFieldSeparator << UrlEncodeField(reason)
        << kFieldSeparator << static_cast<uint32>(srcBag)
        << kFieldSeparator << static_cast<uint32>(srcSlot)
        << kFieldSeparator << srcItemId;

    SendAddonPacket(requester, replyType, "INVENTORY_ITEM_USE", payload.str());
}
// MB_ITEM_USE_V1_END

// MB_ITEM_SELL_SINGLE_V1_BEGIN
void RunInventoryItemSellCommand(
    Player* requester,
    ChatMsg replyType,
    std::string const& botName,
    std::string const& requestToken,
    uint8 srcBag,
    uint8 srcSlot,
    uint32 srcItemId,
    uint32 srcCount,
    std::string const& expectedGuid)
{
    std::string const trimmedBotName = Trim(botName);
    std::string const token = Trim(requestToken);
    Player* const bot = FindAuthorizedLocalInventoryBot(requester, trimmedBotName);
    std::string const effectiveBotName = bot ? bot->GetName() : trimmedBotName;

    std::string reason;
    uint32 soldCount = 0;

    if (!ConsumeInventoryItemSellRateLimit(requester))
        reason = "RATE_LIMIT";
    else if (!bot)
        reason = "NO_BOT";
    else
    {
        PlayerbotAI* const botAI = GetBotAI(bot);
        if (!botAI || !botAI->GetSecurity() ||
            !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
            reason = "FORBIDDEN";
        else if (!RegisterInventoryItemSellToken(requester, token))
            reason = "DUPLICATE";
        else if (!requester || !requester->GetSession())
            reason = "NO_REQUESTER_SESSION";
        else if (!bot->GetSession())
            reason = "NO_BOT_SESSION";
        else if (!bot->IsInWorld())
            reason = "BOT_NOT_IN_WORLD";
        else if (!bot->IsAlive())
            reason = "BOT_DEAD";
        else if (bot->GetTradeData())
            reason = "TRADE_ACTIVE";
        else if (!IsInventoryItemEquipSourcePositionAllowed(bot, srcBag, srcSlot))
            reason = "BAD_POSITION";
        else
        {
            InventoryItemMovePositionState const sourceState =
                ReadInventoryItemMovePositionState(bot, srcBag, srcSlot);

            if (!InventoryItemMoveStateMatchesExpected(sourceState, srcItemId, srcCount) ||
                std::to_string(sourceState.guidCounter) != expectedGuid)
                reason = "SOURCE_STALE";
            else
            {
                Item* const sourceItem = bot->GetItemByPos(srcBag, srcSlot);
                ItemTemplate const* const itemTemplate = sourceItem ? sourceItem->GetTemplate() : nullptr;
                if (!sourceItem || !itemTemplate)
                    reason = "SOURCE_STALE";
                else if (sourceItem->IsNotEmptyBag())
                    reason = "NONEMPTY_BAG";
                else if (itemTemplate->Class == ITEM_CLASS_QUEST || WouldSellQuestObjective(bot, sourceItem))
                    reason = "QUEST_ITEM";
                else if (itemTemplate->Class == ITEM_CLASS_KEY)
                    reason = "KEY_ITEM";
                else if (sourceItem->GetEntry() == 6948)
                    reason = "HEARTHSTONE";
                else if (!itemTemplate->SellPrice)
                    reason = "NO_SELL_PRICE";
                else
                {
                    AiObjectContext* const context = botAI->GetAiObjectContext();
                    if (context && context->GetValue<ItemUsage>("item usage", sourceItem->GetEntry())->Get() == ITEM_USAGE_QUEST)
                        reason = "QUEST_ITEM";
                    else
                    {
                        Creature* const vendor = FindNearbyInteractiveVendor(bot);
                        if (!vendor)
                            reason = "VENDOR_NOT_FOUND";
                        else if (SellVerifiedInventoryStack(bot, botAI, vendor, sourceItem, reason))
                        {
                            soldCount = srcCount;
                            reason = "OK";
                        }
                    }
                }
            }
        }
    }

    if (reason.empty())
        reason = "FAILED";

    std::ostringstream payload;
    payload << UrlEncodeField(effectiveBotName)
        << kFieldSeparator << token
        << kFieldSeparator << (soldCount > 0 ? "OK" : "ERR")
        << kFieldSeparator << UrlEncodeField(reason)
        << kFieldSeparator << static_cast<uint32>(srcBag)
        << kFieldSeparator << static_cast<uint32>(srcSlot)
        << kFieldSeparator << srcItemId
        << kFieldSeparator << soldCount;

    SendAddonPacket(requester, replyType, "INVENTORY_ITEM_SELL", payload.str());
}
// MB_ITEM_SELL_SINGLE_V1_END
// MB_VENDOR_BUYBACK_V1_BEGIN
struct VendorBuybackEntry
{
    uint32 slot = 0;
    uint32 itemId = 0;
    uint32 count = 0;
    uint32 price = 0;
    uint32 timestamp = 0;
};

void SendVendorBuybackEnd(
    Player* requester,
    ChatMsg replyType,
    std::string const& botName,
    std::string const& requestToken,
    char const* status,
    std::string const& reason,
    uint32 count)
{
    std::ostringstream payload;
    payload << UrlEncodeField(botName)
        << kFieldSeparator << requestToken
        << kFieldSeparator << status
        << kFieldSeparator << UrlEncodeField(reason)
        << kFieldSeparator << count;

    SendAddonPacket(requester, replyType, "BUYBACK_END", payload.str());
}

void SendVendorBuybackPackets(
    Player* requester,
    ChatMsg replyType,
    std::string const& botName,
    std::string const& requestToken)
{
    std::string const trimmedBotName = Trim(botName);
    std::string const token = Trim(requestToken);
    Player* const bot = FindAuthorizedLocalInventoryBot(requester, trimmedBotName);
    std::string const effectiveBotName = bot ? bot->GetName() : trimmedBotName;
    std::string reason;

    if (!ConsumeVendorBuybackRateLimit(requester))
        reason = "RATE_LIMIT";
    else if (!bot)
        reason = "NO_BOT";
    else
    {
        PlayerbotAI* const botAI = GetBotAI(bot);
        if (!botAI || !botAI->GetSecurity() ||
            !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
            reason = "FORBIDDEN";
        else if (!requester || !requester->GetSession())
            reason = "NO_REQUESTER_SESSION";
        else if (!bot->GetSession())
            reason = "NO_BOT_SESSION";
        else if (!bot->IsInWorld())
            reason = "BOT_NOT_IN_WORLD";
        else if (!bot->IsAlive())
            reason = "BOT_DEAD";
        else if (!FindNearbyInteractiveVendor(bot))
            reason = "VENDOR_NOT_FOUND";
    }

    if (!reason.empty())
    {
        SendVendorBuybackEnd(requester, replyType, effectiveBotName, token, "ERR", reason, 0);
        return;
    }

    std::vector<VendorBuybackEntry> entries;
    entries.reserve(BUYBACK_SLOT_END - BUYBACK_SLOT_START);

    for (uint32 slot = BUYBACK_SLOT_START; slot < BUYBACK_SLOT_END; ++slot)
    {
        Item* const item = bot->GetItemFromBuyBackSlot(slot);
        if (!item)
            continue;

        VendorBuybackEntry entry;
        entry.slot = slot;
        entry.itemId = item->GetEntry();
        entry.count = item->GetCount();
        entry.price = bot->GetUInt32Value(PLAYER_FIELD_BUYBACK_PRICE_1 + slot - BUYBACK_SLOT_START);
        entry.timestamp = bot->GetUInt32Value(PLAYER_FIELD_BUYBACK_TIMESTAMP_1 + slot - BUYBACK_SLOT_START);
        entries.push_back(entry);
    }

    std::ostringstream beginPayload;
    beginPayload << UrlEncodeField(effectiveBotName)
        << kFieldSeparator << token
        << kFieldSeparator << entries.size();
    SendAddonPacket(requester, replyType, "BUYBACK_BEGIN", beginPayload.str());

    for (VendorBuybackEntry const& entry : entries)
    {
        std::ostringstream itemPayload;
        itemPayload << UrlEncodeField(effectiveBotName)
            << kFieldSeparator << token
            << kFieldSeparator << entry.slot
            << kFieldSeparator << entry.itemId
            << kFieldSeparator << entry.count
            << kFieldSeparator << entry.price
            << kFieldSeparator << entry.timestamp;
        SendAddonPacket(requester, replyType, "BUYBACK_ITEM", itemPayload.str());
    }

    SendVendorBuybackEnd(
        requester, replyType, effectiveBotName, token, "OK", "OK", static_cast<uint32>(entries.size()));
}

void RunVendorBuybackCommand(
    Player* requester,
    ChatMsg replyType,
    std::string const& botName,
    std::string const& requestToken,
    uint32 slot,
    uint32 expectedItemId,
    uint32 expectedCount,
    uint32 expectedPrice)
{
    std::string const trimmedBotName = Trim(botName);
    std::string const token = Trim(requestToken);
    Player* const bot = FindAuthorizedLocalInventoryBot(requester, trimmedBotName);
    std::string const effectiveBotName = bot ? bot->GetName() : trimmedBotName;
    std::string reason;
    bool purchased = false;

    if (!ConsumeVendorBuybackRateLimit(requester))
        reason = "RATE_LIMIT";
    else if (!bot)
        reason = "NO_BOT";
    else
    {
        PlayerbotAI* const botAI = GetBotAI(bot);
        if (!botAI || !botAI->GetSecurity() ||
            !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
            reason = "FORBIDDEN";
        else if (!RegisterVendorBuybackToken(requester, token))
            reason = "DUPLICATE";
        else if (!requester || !requester->GetSession())
            reason = "NO_REQUESTER_SESSION";
        else if (!bot->GetSession())
            reason = "NO_BOT_SESSION";
        else if (!bot->IsInWorld())
            reason = "BOT_NOT_IN_WORLD";
        else if (!bot->IsAlive())
            reason = "BOT_DEAD";
        else if (slot < BUYBACK_SLOT_START || slot >= BUYBACK_SLOT_END)
            reason = "BAD_SLOT";
        else
        {
            Item* const sourceItem = bot->GetItemFromBuyBackSlot(slot);
            uint32 const actualPrice = bot->GetUInt32Value(
                PLAYER_FIELD_BUYBACK_PRICE_1 + slot - BUYBACK_SLOT_START);

            if (!sourceItem ||
                sourceItem->GetEntry() != expectedItemId ||
                sourceItem->GetCount() != expectedCount ||
                actualPrice != expectedPrice)
            {
                reason = "SOURCE_STALE";
            }
            else
            {
                Creature* const vendor = FindNearbyInteractiveVendor(bot);
                if (!vendor)
                    reason = "VENDOR_NOT_FOUND";
                else if (!bot->HasEnoughMoney(actualPrice))
                    reason = "NOT_ENOUGH_MONEY";
                else
                {
                    ItemPosCountVec destination;
                    InventoryResult const canStore =
                        bot->CanStoreItem(NULL_BAG, NULL_SLOT, destination, sourceItem, false);
                    if (canStore != EQUIP_ERR_OK)
                    {
                        reason = "CANNOT_STORE";
                    }
                    else
                    {
                        WorldPacket packet(CMSG_BUYBACK_ITEM);
                        packet << vendor->GetGUID() << slot;

                        WorldPackets::Item::BuybackItem buybackPacket(std::move(packet));
                        buybackPacket.Read();
                        bot->GetSession()->HandleBuybackItem(buybackPacket);

                        purchased = bot->GetItemFromBuyBackSlot(slot) == nullptr;
                        reason = purchased ? "OK" : "FAILED";
                    }
                }
            }
        }
    }

    if (reason.empty())
        reason = "FAILED";

    std::ostringstream payload;
    payload << UrlEncodeField(effectiveBotName)
        << kFieldSeparator << token
        << kFieldSeparator << (purchased ? "OK" : "ERR")
        << kFieldSeparator << UrlEncodeField(reason)
        << kFieldSeparator << slot
        << kFieldSeparator << expectedItemId
        << kFieldSeparator << expectedCount
        << kFieldSeparator << expectedPrice;

    SendAddonPacket(requester, replyType, "BUYBACK_RESULT", payload.str());
}
// MB_VENDOR_BUYBACK_V1_END


// MB_OPEN_JUNK_RESIDUAL_V1_BEGIN
void SendInventoryItemActionResult(Player* requester, ChatMsg replyType,
    std::string const& botName, std::string const& token, std::string const& action,
    uint32 itemId, std::string const& reason, uint32 moved)
{
    std::ostringstream payload;
    payload << UrlEncodeField(botName)
        << kFieldSeparator << token
        << kFieldSeparator << action
        << kFieldSeparator << itemId
        << kFieldSeparator << (moved && reason == "OK" ? "OK" : "ERR")
        << kFieldSeparator << UrlEncodeField(reason)
        << kFieldSeparator << moved;
    SendAddonPacket(requester, replyType, "INVENTORY_ITEM_ACTION", payload.str());
}

struct ResidualJunkOpen
{
    ObjectGuid botGuid;
    ObjectGuid itemGuid;
    uint32 itemId;
    uint32 spellId;
    uint32 stackBefore;
    uint32 totalBefore;
    uint32 mapId;
    uint32 instanceId;
};

bool WasResidualJunkConsumed(Player* bot, ResidualJunkOpen const& pending)
{
    Item* const remaining = bot->GetItemByGuid(pending.itemGuid);
    // Require both a change to the original stack and a net decrease, including bank.
    return pending.stackBefore > 0 && pending.totalBefore > 0 &&
        ((!remaining && pending.stackBefore == 1) ||
            (remaining && remaining->GetEntry() == pending.itemId && remaining->GetCount() == pending.stackBefore - 1)) &&
        bot->GetItemCount(pending.itemId, true) == pending.totalBefore - 1;
}

bool IsResidualJunkCastActive(Player* bot, ResidualJunkOpen const& pending)
{
    Spell* const spell = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL);
    return spell && bot->IsNonMeleeSpellCast(false) &&
        spell->GetSpellInfo()->Id == pending.spellId && spell->m_castItemGUID == pending.itemGuid;
}

void ScheduleResidualJunkOpenCheck(Player* requester, ChatMsg replyType,
    std::string const& botName, std::string const& token, ResidualJunkOpen const& pending, uint32 attemptsLeft)
{
    // Only the requester is captured as a pointer, on its own event processor.
    // Resolve the target again on every check; never retain an Item, Spell or bot pointer.
    requester->m_Events.AddEventAtOffset([requester, replyType, botName, token, pending, attemptsLeft]()
    {
        if (!requester->GetSession())
            return;

        if (!requester->IsInWorld() || requester->IsBeingTeleported() ||
            requester->GetMapId() != pending.mapId || requester->GetInstanceId() != pending.instanceId)
        {
            SendInventoryItemActionResult(requester, replyType, botName, token, "OPEN_ITEMS", pending.itemId, "OPEN_FAILED", 0);
            return;
        }

        Player* const bot = FindAuthorizedLocalInventoryBot(requester, botName);
        if (!bot || bot->GetGUID() != pending.botGuid)
        {
            SendInventoryItemActionResult(requester, replyType, botName, token, "OPEN_ITEMS", pending.itemId, "OPEN_FAILED", 0);
            return;
        }

        if (IsResidualJunkCastActive(bot, pending))
        {
            if (attemptsLeft > 1)
                ScheduleResidualJunkOpenCheck(requester, replyType, botName, token, pending, attemptsLeft - 1);
            else
                SendInventoryItemActionResult(requester, replyType, botName, token, "OPEN_ITEMS", pending.itemId, "OPEN_FAILED", 0);
            return;
        }

        bool const consumed = WasResidualJunkConsumed(bot, pending);
        SendInventoryItemActionResult(requester, replyType, botName, token, "OPEN_ITEMS", pending.itemId,
            consumed ? "OK" : "OPEN_FAILED", consumed ? 1 : 0);
    }, std::chrono::milliseconds(250));
}

// True means an ACK is deferred. Otherwise the caller sends its usual immediate ACK.
bool TryOpenResidualJunk(Player* requester, Player* bot, PlayerbotAI* botAI, ChatMsg replyType,
    std::string const& botName, std::string const& token, uint32& itemId, uint32& moved, std::string& reason)
{
    // Reuse the current Playerbots classifier (clams / loot-creating junk).
    Item* const item = botAI->FindOpenJunkItem();
    if (!item)
    {
        reason = "NO_OPENABLE_ITEM";
        return false;
    }

    reason = "OPEN_FAILED";
    ItemTemplate const* const proto = item->GetTemplate();
    if (!proto || item->m_lootGenerated || proto->StartQuest || proto->HasFlag(ITEM_FLAG_HAS_LOOT) ||
        bot->CanUseItem(item) != EQUIP_ERR_OK || !bot->IsAlive() || bot->isMoving() ||
        bot->IsNonMeleeSpellCast(false) || !bot->SpellQueue.empty())
        return false;

    itemId = item->GetEntry();
    uint32 const spellId = proto->Spells[0].SpellId;
    SpellInfo const* const spellInfo = sSpellMgr->GetSpellInfo(spellId);
    if (!spellInfo || proto->Spells[0].SpellTrigger != ITEM_SPELLTRIGGER_ON_USE ||
        spellInfo->Effects[0].Effect != SPELL_EFFECT_CREATE_RANDOM_ITEM || spellInfo->IsChanneled() ||
        spellInfo->CalcCastTime(bot) > 10000 ||
        (spellInfo->Targets & (TARGET_FLAG_ITEM | TARGET_FLAG_GAMEOBJECT | TARGET_FLAG_TRADE_ITEM)) ||
        bot->GetSpellHistory()->HasCooldown(spellId, itemId) ||
        !bot->CanExecutePendingSpellCastRequest(spellInfo, itemId) ||
        !botAI->CanCastSpell(spellId, bot, false, nullptr, item))
        return false;

    // Do not dispatch extra on-use spells from custom multi-spell items by this path.
    for (uint8 i = 1; i < MAX_ITEM_PROTO_SPELLS; ++i)
        if (proto->Spells[i].SpellId && proto->Spells[i].SpellTrigger == ITEM_SPELLTRIGGER_ON_USE)
            return false;

    ResidualJunkOpen const pending{bot->GetGUID(), item->GetGUID(), itemId, spellId,
        item->GetCount(), bot->GetItemCount(itemId, true), requester->GetMapId(), requester->GetInstanceId()};
    // Use the ordinary Core item-use handler with an explicit self target, not a chat action.
    WorldPacket packet(CMSG_USE_ITEM);
    packet << item->GetBagSlot() << item->GetSlot() << uint8(1) << spellId
           << pending.itemGuid << uint32(0) << uint8(0);
    packet << uint32(TARGET_FLAG_UNIT) << bot->GetPackGUID();
    bot->GetSession()->HandleUseItemOpcode(packet);

    // The handler may have destroyed the item. Never dereference it afterwards.
    if (WasResidualJunkConsumed(bot, pending))
    {
        moved = 1;
        reason = "OK";
        return false;
    }

    if (IsResidualJunkCastActive(bot, pending))
    {
        ScheduleResidualJunkOpenCheck(requester, replyType, botName, token, pending, 48);
        return true;
    }

    return false;
}
// MB_OPEN_JUNK_RESIDUAL_V1_END

void RunInventoryItemActionCommand(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& requestToken, std::string const& actionValue, std::string const& itemIdValue, std::string const& countValue)
{
    std::string const trimmedBotName = Trim(botName);
    std::string const token = Trim(requestToken);
    std::string const action = ToUpper(Trim(actionValue));
    uint32 itemId = 0;
    uint32 requestedCount = 0;
    bool zeroParamsInvalid = false;
    if (action == "SELL_GREY" || action == "SELL_VENDOR" || action == "OPEN_ITEMS")
    {
        if (Trim(itemIdValue) != "0" || Trim(countValue) != "0")
            zeroParamsInvalid = true;
    }
    else
    {
        TryParseUint32Field(Trim(itemIdValue), 1, std::numeric_limits<uint32>::max(), itemId);
        TryParseUint32Field(Trim(countValue), 0, kMaxItemActionCount, requestedCount);
    }

    Player* const bot = FindAuthorizedLocalInventoryBot(requester, trimmedBotName);
    std::string const effectiveBotName = bot ? bot->GetName() : trimmedBotName;

    std::string reason;
    uint32 moved = 0;
    if (!ConsumeItemActionRateLimit(requester))
    {
        reason = "RATE_LIMIT";
    }
    else if (!bot)
    {
        reason = "NO_BOT";
    }
    else
    {
        PlayerbotAI* const botAI = GetBotAI(bot);
        if (!botAI || !botAI->GetSecurity() ||
            !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
        {
            reason = "FORBIDDEN";
        }
        else if (action == "BANK_DEPOSIT")
            moved = MoveMatchingBagItemsToBank(bot, itemId, requestedCount, reason);
        else if (action == "BANK_WITHDRAW")
            moved = MoveMatchingBankItemsToBags(bot, itemId, requestedCount, reason);
        else if (action == "GBANK_DEPOSIT")
            moved = MoveMatchingBagItemsToGuildBank(requester, bot, itemId, requestedCount, reason);
        else if (action == "GBANK_WITHDRAW")
            moved = MoveMatchingGuildBankItemsToBags(requester, bot, itemId, requestedCount, reason);
        else if (action == "BUY_ITEM")
            moved = BuyMatchingVendorItem(bot, itemId, requestedCount, reason);
        else if (action == "SELL_GREY")
        {
            if (zeroParamsInvalid)
                reason = "BAD_REQUEST";
            else
                moved = SellGreyBagItems(bot, reason);
        }
        else if (action == "SELL_VENDOR")
        {
            if (zeroParamsInvalid)
                reason = "BAD_REQUEST";
            else
                moved = SellVendorBagItems(bot, reason);
        }
        else if (action == "OPEN_ITEMS")
        {
            if (zeroParamsInvalid)
            {
                reason = "BAD_REQUEST";
            }
            else if (!bot->GetSession())
            {
                reason = "NO_SESSION";
            }
            else
            {
                // MB_OPEN_ITEMS_RESIDUAL_V1_BEGIN
                // OPEN_ITEMS is manual/residual only. Playerbots already runs "open items"
                // automatically from the "item push result" world-packet trigger.
                AiObjectContext* const context = botAI->GetAiObjectContext();
                if (!context)
                {
                    reason = "OPEN_FAILED";
                }
                else
                {
                    bool autoOpenPending = false;
                    Trigger* const itemPushTrigger = context->GetTrigger("item push result");
                    if (itemPushTrigger)
                    {
                        Event pendingItemPush = itemPushTrigger->Check();
                        autoOpenPending = !pendingItemPush.getPacket().empty();
                    }

                    if (autoOpenPending)
                    {
                        reason = "AUTO_OPEN_PENDING";
                    }
                    else
                    {
                        auto isResidualOpenable = [bot](Item* candidate) -> bool
                        {
                            if (!candidate || candidate->m_lootGenerated)
                                return false;

                            ItemTemplate const* const itemTemplate = candidate->GetTemplate();
                            if (!itemTemplate || bot->CanUseItem(itemTemplate) != EQUIP_ERR_OK ||
                                !itemTemplate->HasFlag(ITEM_FLAG_HAS_LOOT))
                            {
                                return false;
                            }

                            if (itemTemplate->LockID != 0 && candidate->IsLocked())
                                return false;

                            return true;
                        };

                        Item* item = nullptr;
                        for (uint8 slot = INVENTORY_SLOT_ITEM_START; !item && slot < INVENTORY_SLOT_ITEM_END; ++slot)
                        {
                            Item* const candidate = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
                            if (isResidualOpenable(candidate))
                                item = candidate;
                        }

                        for (uint8 bag = INVENTORY_SLOT_BAG_START; !item && bag < INVENTORY_SLOT_BAG_END; ++bag)
                        {
                            Bag* const container = bot->GetBagByPos(bag);
                            if (!container)
                                continue;

                            for (uint32 slot = 0; !item && slot < container->GetBagSize(); ++slot)
                            {
                                Item* const candidate = bot->GetItemByPos(bag, static_cast<uint8>(slot));
                                if (isResidualOpenable(candidate))
                                    item = candidate;
                            }
                        }

                        if (!item)
                        {
                            if (TryOpenResidualJunk(requester, bot, botAI, replyType, effectiveBotName, token, itemId, moved, reason))
                                return; // the requester-owned verification sends the final ACK
                        }
                        else
                        {
                            uint8 const bag = item->GetBagSlot();
                            uint8 const slot = item->GetSlot();
                            ObjectGuid const itemGuid = item->GetGUID();
                            itemId = item->GetEntry();

                            WorldPacket packet(CMSG_OPEN_ITEM);
                            packet << bag << slot;
                            bot->GetSession()->HandleOpenItemOpcode(packet);

                            if (item->m_lootGenerated)
                            {
                                LootObject lootObject;
                                lootObject.guid = itemGuid;
                                context->GetValue<LootObject>("loot target")->Set(lootObject);
                                moved = 1;
                            }
                            else
                            {
                                reason = "OPEN_FAILED";
                            }
                        }
                    }
                }
                // MB_OPEN_ITEMS_RESIDUAL_V1_END
            }
        }
        else
            reason = "BAD_ACTION";
    }

    if (moved && ((action != "SELL_GREY" && action != "SELL_VENDOR") || reason.empty()))
        reason = "OK";
    else if (reason.empty())
        reason = "FAILED";

    SendInventoryItemActionResult(requester, replyType, effectiveBotName, token, action, itemId, reason, moved);
}

void SendEnchantTradePackets(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& requestToken)
{
    std::string const trimmedBotName = Trim(botName);
    std::string const token = Trim(requestToken);
    Player* const bot = FindBotByName(requester, trimmedBotName);
    std::string const effectiveBotName = bot ? bot->GetName() : trimmedBotName;
    std::string reason = "OK";

    if (!ConsumeEnchantTradeRateLimit(requester))
        reason = "RATE_LIMIT";
    else if (!bot)
        reason = "NO_BOT";
    else
    {
        PlayerbotAI* const botAI = GetBotAI(bot);
        if (!botAI || !botAI->GetSecurity() ||
            !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
        {
            reason = "FORBIDDEN";
        }
        else if (!bot->HasSkill(SKILL_ENCHANTING))
            reason = "NOT_ENCHANTER";
    }

    uint32 const skillValue = bot && bot->HasSkill(SKILL_ENCHANTING) ? bot->GetSkillValue(SKILL_ENCHANTING) : 0;
    uint32 const maxSkill = bot && bot->HasSkill(SKILL_ENCHANTING) ? bot->GetMaxSkillValue(SKILL_ENCHANTING) : 0;
    bool const ok = reason == "OK";

    std::ostringstream beginPayload;
    beginPayload << UrlEncodeField(effectiveBotName)
        << kFieldSeparator << token
        << kFieldSeparator << (ok ? "OK" : "ERR")
        << kFieldSeparator << UrlEncodeField(reason)
        << kFieldSeparator << skillValue
        << kFieldSeparator << maxSkill;
    SendAddonPacket(requester, replyType, "ENCHANT_TRADE_BEGIN", beginPayload.str());

    uint32 count = 0;
    if (ok)
    {
        for (EnchantTradeEntryData const& entry : BuildEnchantTradeEntries(bot))
        {
            std::ostringstream payload;
            payload << UrlEncodeField(effectiveBotName)
                << kFieldSeparator << token
                << kFieldSeparator << entry.spellId
                << kFieldSeparator << UrlEncodeField(entry.difficulty)
                << kFieldSeparator << entry.available
                << kFieldSeparator << entry.hasTools
                << kFieldSeparator << entry.materials.size();
            if (!IsAddonPacketWithinBudget("ENCHANT_TRADE_ITEM", payload.str()))
                continue;

            SendAddonPacket(requester, replyType, "ENCHANT_TRADE_ITEM", payload.str());
            uint32 materialIndex = 0;
            for (EnchantTradeMaterialData const& material : entry.materials)
            {
                ++materialIndex;
                std::ostringstream materialPayload;
                materialPayload << UrlEncodeField(effectiveBotName)
                    << kFieldSeparator << token
                    << kFieldSeparator << entry.spellId
                    << kFieldSeparator << materialIndex
                    << kFieldSeparator << material.itemId
                    << kFieldSeparator << material.required
                    << kFieldSeparator << material.available;
                if (IsAddonPacketWithinBudget("ENCHANT_TRADE_MATERIAL", materialPayload.str()))
                    SendAddonPacket(requester, replyType, "ENCHANT_TRADE_MATERIAL", materialPayload.str());
            }
            ++count;
        }
    }

    std::ostringstream endPayload;
    endPayload << UrlEncodeField(effectiveBotName)
        << kFieldSeparator << token
        << kFieldSeparator << (ok ? "OK" : "ERR")
        << kFieldSeparator << UrlEncodeField(reason)
        << kFieldSeparator << count;
    SendAddonPacket(requester, replyType, "ENCHANT_TRADE_END", endPayload.str());
}

std::string ValidateEnchantTradeContext(Player* requester, Player* bot, uint32 spellId, SpellInfo const*& spellInfo)
{
    if (!requester || !bot)
        return "BAD_REQUEST";

    PlayerbotAI* const botAI = GetBotAI(bot);
    if (!botAI || !botAI->GetSecurity() ||
        !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
    {
        return "FORBIDDEN";
    }

    if (!bot->GetSession())
        return "NO_SESSION";

    std::string const identityReason = ValidateEnchantTradeSpellIdentity(bot, spellId, spellInfo);
    if (identityReason != "OK")
        return identityReason;

    if (!BotHasRecipeRequiredTools(bot, spellInfo))
        return "MISSING_TOOLS";

    uint32 materialsAvailable = 0;
    std::vector<EnchantTradeMaterialData> materials;
    BuildEnchantTradeMaterials(spellInfo, BuildBotInventoryItemCounts(bot), materials, materialsAvailable);
    if (!materialsAvailable)
        return "NO_MATERIALS";

    if (bot->IsInCombat())
        return "IN_COMBAT";
    if (bot->HasUnitState(UNIT_STATE_LOST_CONTROL))
        return "LOST_CONTROL";
    if (bot->IsFlying() || bot->HasUnitState(UNIT_STATE_IN_FLIGHT))
        return "IN_FLIGHT";
    if (bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL) != nullptr)
        return "CHANNELING";
    if (bot->GetSpellHistory()->HasCooldown(spellId, 0, true))
        return "NOT_READY";
    if (!bot->IsStandState())
    {
        bot->SetStandState(UNIT_STAND_STATE_STAND);
        return "NOT_STANDING";
    }

    uint32 const castTime = !spellInfo->IsChanneled() ? spellInfo->CalcCastTime(bot) : spellInfo->GetDuration();
    if ((castTime || spellInfo->IsAutoRepeatRangedSpell()) && bot->isMoving())
        return "MOVING";

    TradeData* const botTrade = bot->GetTradeData();
    TradeData* const requesterTrade = requester ? requester->GetTradeData() : nullptr;
    if (!botTrade || !requesterTrade)
        return "NO_TRADE";
    if (botTrade->GetTrader() != requester || requesterTrade->GetTrader() != bot)
        return "WRONG_TRADER";
    if (!requesterTrade->GetItem(TRADE_SLOT_NONTRADED))
        return "NO_TRADE_ITEM";
    if (botTrade->GetSpell())
        return "ALREADY_ENCHANTED";

    return "OK";
}

void RunEnchantTradeCommand(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& requestToken, std::string const& spellIdValue)
{
    std::string const trimmedBotName = Trim(botName);
    std::string const token = Trim(requestToken);
    uint32 spellId = 0;
    TryParseUint32Field(Trim(spellIdValue), 1, std::numeric_limits<uint32>::max(), spellId);

    Player* const bot = FindBotByName(requester, trimmedBotName);
    std::string const effectiveBotName = bot ? bot->GetName() : trimmedBotName;
    std::string reason = "OK";
    bool accepted = false;

    if (!ConsumeEnchantTradeRateLimit(requester))
        reason = "RATE_LIMIT";
    else if (!bot)
        reason = "NO_BOT";
    else
    {
        SpellInfo const* spellInfo = nullptr;
        reason = ValidateEnchantTradeContext(requester, bot, spellId, spellInfo);
        if (reason == "OK")
        {
            SpellCastTargets targets;
            targets.SetTradeItemTarget(bot);

            // Mirror the native TradeHandler validation path without preparing a
            // heap-allocated Spell here. The Core owns final spell preparation
            // when the normal trade is accepted.
            Spell spell(bot, spellInfo, TRIGGERED_FULL_MASK);
            spell.m_targets = targets;
            SpellCastResult const result = spell.CheckCast(true);
            if (result == SPELL_FAILED_EQUIPPED_ITEM_CLASS)
                reason = "BAD_TARGET";
            else
                reason = GetSpellCastFailureReason(result);

            if (result == SPELL_CAST_OK)
            {
                TradeData* const botTrade = bot->GetTradeData();
                if (!botTrade)
                    reason = "NO_TRADE";
                else
                {
                    botTrade->SetSpell(spellId);
                    accepted = true;
                }
            }
        }
    }

    std::ostringstream payload;
    payload << UrlEncodeField(effectiveBotName)
        << kFieldSeparator << token
        << kFieldSeparator << spellId
        << kFieldSeparator << (accepted ? "OK" : "ERR")
        << kFieldSeparator << UrlEncodeField(reason)
        << kFieldSeparator << (accepted ? 1 : 0);
    SendAddonPacket(requester, replyType, "ENCHANT_TRADE_RESULT", payload.str());
}

void RunProfessionRecipeCraftCommand(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& requestToken, std::string const& skillIdValue, std::string const& spellIdValue, std::string const& itemIdValue)
{
    if (!requester || !requester->GetSession())
        return;

    std::string const trimmedBotName = Trim(botName);
    std::string const token = Trim(requestToken);
    uint32 skillId = 0;
    uint32 spellId = 0;
    uint32 expectedItemId = 0;
    TryParseUint32Field(Trim(skillIdValue), 1, std::numeric_limits<uint32>::max(), skillId);
    TryParseUint32Field(Trim(spellIdValue), 1, std::numeric_limits<uint32>::max(), spellId);
    TryParseUint32Field(Trim(itemIdValue), 0, std::numeric_limits<uint32>::max(), expectedItemId);

    Player* const bot = FindBotByName(requester, trimmedBotName);
    std::string const effectiveBotName = bot ? bot->GetName() : trimmedBotName;
    PlayerbotAI* const botAI = bot ? GetBotAI(bot) : nullptr;

    uint32 actualItemId = expectedItemId;
    std::string result = "OK";
    if (!ConsumeCraftRecipeRateLimit(requester))
        result = "RATE_LIMIT";
    else if (!RegisterCraftRecipeToken(requester, token))
        result = "REPLAY";
    else if (botAI && (!botAI->GetSecurity() ||
        !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester)))
        result = "FORBIDDEN";
    else
        result = ValidateProfessionRecipeCraft(bot, skillId, spellId, expectedItemId, actualItemId);

    if (result == "OK")
    {
        SpellInfo const* const spellInfo = sSpellMgr->GetSpellInfo(spellId);
        if (ProfessionRecipeRequiresExactItemTarget(spellInfo))
            result = "TARGET_REQUIRED";
        else
            result = CastProfessionRecipe(bot, spellId);
    }

    std::ostringstream payload;
    payload << UrlEncodeField(effectiveBotName)
        << kFieldSeparator << token
        << kFieldSeparator << skillId
        << kFieldSeparator << spellId
        << kFieldSeparator << actualItemId
        << kFieldSeparator << (result == "OK" ? "OK" : "ERR")
        << kFieldSeparator << UrlEncodeField(result);

    SendAddonPacket(requester, replyType, "PROFESSION_RECIPE_CRAFT", payload.str());
}


// MB_CRAFT_RECIPE_TARGET_V1_COMMAND_BEGIN
void RunProfessionRecipeTargetCommand(
    Player* requester,
    ChatMsg replyType,
    std::string const& botName,
    std::string const& requestToken,
    uint32 skillId,
    uint32 spellId,
    uint32 targetBag,
    uint32 targetSlot,
    uint32 targetItemId)
{
    if (!requester || !requester->GetSession())
        return;

    std::string const trimmedBotName = Trim(botName);
    std::string const token = Trim(requestToken);
    Player* const bot = FindBotByName(requester, trimmedBotName);
    std::string const effectiveBotName = bot ? bot->GetName() : trimmedBotName;

    std::string reason = "OK";
    Item* targetItem = nullptr;
    PlayerbotAI* const botAI = bot ? GetBotAI(bot) : nullptr;

    if (!ConsumeCraftRecipeTargetRateLimit(requester))
        reason = "RATE_LIMIT";
    else if (!RegisterCraftRecipeTargetToken(requester, token))
        reason = "REPLAY";
    else if (!bot)
        reason = "NO_BOT";
    else if (!bot->GetSession() || !bot->IsInWorld())
        reason = "BOT_UNAVAILABLE";
    else if (!bot->IsAlive())
        reason = "BOT_DEAD";
    else if (!botAI)
        reason = "NO_AI";
    else if (!botAI->GetSecurity() ||
        !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
        reason = "FORBIDDEN";
    else if (!IsAllowedProfessionRecipeTargetPosition(targetBag, targetSlot))
        reason = "BAD_TARGET_POSITION";
    else if (!bot->IsValidPos(static_cast<uint8>(targetBag), static_cast<uint8>(targetSlot), true))
        reason = "BAD_TARGET_POSITION";
    else
    {
        targetItem = bot->GetItemByPos(static_cast<uint8>(targetBag), static_cast<uint8>(targetSlot));
        if (!targetItem)
            reason = "MISSING_TARGET_ITEM";
        else if (targetItem->GetEntry() != targetItemId)
            reason = "TARGET_STALE";
    }

    uint32 ignoredCreatedItemId = 0;
    if (reason == "OK")
        reason = ValidateProfessionRecipeCraft(bot, skillId, spellId, 0, ignoredCreatedItemId);

    SpellInfo const* const spellInfo = reason == "OK" ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
    if (reason == "OK" && !ProfessionRecipeRequiresExactItemTarget(spellInfo))
        reason = "NOT_ITEM_TARGET_RECIPE";

    if (reason == "OK")
        reason = CastProfessionRecipeTarget(bot, spellId, targetItem);

    std::string const status = reason == "OK" ? "OK" : "ERR";
    std::ostringstream payload;
    payload << token
        << kFieldSeparator << UrlEncodeField(effectiveBotName)
        << kFieldSeparator << status
        << kFieldSeparator << UrlEncodeField(reason)
        << kFieldSeparator << skillId
        << kFieldSeparator << spellId
        << kFieldSeparator << targetBag
        << kFieldSeparator << targetSlot
        << kFieldSeparator << targetItemId;

    SendAddonPacket(requester, replyType, "CRAFT_RECIPE_TARGET_RESULT", payload.str());
}
// MB_CRAFT_RECIPE_TARGET_V1_END

void RunOutfitCommand(Player* requester, ChatMsg replyType, std::string const& botName, std::string const& requestToken, std::string const& encodedSuffix, std::string const& persistToken)
{
    std::string const trimmedBotName = Trim(botName);
    std::string const token = Trim(requestToken);
    std::string const suffix = SanitizeOutfitCommandSuffix(UrlDecodeField(encodedSuffix));
    Player* const bot = FindAuthorizedLocalOutfitBot(requester, trimmedBotName);
    std::string const effectiveBotName = bot ? bot->GetName() : trimmedBotName;

    bool const persist = persistToken == "1";

    bool ok = false;
    if (bot && IsAllowedOutfitCommandSuffix(suffix))
        ok = ApplyBridgeNativeOutfitCommand(bot, suffix, persist);

    std::ostringstream payload;
    payload << UrlEncodeField(effectiveBotName)
        << kFieldSeparator << token
        << kFieldSeparator << (ok ? "OK" : "ERR");

    SendAddonPacket(requester, replyType, "OUTFITS_CMD", payload.str());
}

bool IsAllowedRTIIcon(std::string const& value)
{
    static std::set<std::string> const allowed = { "STAR", "CIRCLE", "DIAMOND", "TRIANGLE", "MOON", "SQUARE", "CROSS", "SKULL" };
    return allowed.find(ToUpper(Trim(value))) != allowed.end();
}

bool IsAllowedRTICommand(std::string const& command)
{
    std::istringstream in(ToUpper(Trim(command)));
    std::vector<std::string> parts;
    std::string part;

    while (in >> part)
        parts.push_back(part);

    if (parts.size() == 3 && (parts[0] == "ATTACK" || parts[0] == "PULL") && parts[1] == "RTI" && parts[2] == "TARGET")
        return true;

    if (parts.size() == 2 && parts[0] == "RTI" && IsAllowedRTIIcon(parts[1]))
        return true;

    if (parts.size() == 3 && parts[0] == "RTI" && parts[1] == "CC" && IsAllowedRTIIcon(parts[2]))
        return true;

    return false;
}

bool IsAllowedPositionCommand(std::string const& command)
{
    return command == "disperse disable" || command.rfind("disperse set ", 0) == 0;
}

bool ApplyNativeDisperseCommand(Player* requester, Player* bot, std::string const& command)
{
    if (!requester || !bot)
        return false;

    PlayerbotAI* const ai = sPlayerbotsMgr.GetPlayerbotAI(bot);
    if (!ai || !ai->GetAiObjectContext())
        return false;

    if (!ai->GetSecurity() ||
        !ai->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
        return false;

    float distance = 0.0f;

    if (command != "disperse disable")
    {
        std::string const prefix = "disperse set ";
        std::string const valueText = Trim(command.substr(prefix.size()));

        char* end = nullptr;
        double const value = std::strtod(valueText.c_str(), &end);
        if (!end || *end != '\0' || !std::isfinite(value) || value <= 0.0 || value > 100.0)
            return false;

        distance = static_cast<float>(value);
    }

    AiObjectContext* const context = ai->GetAiObjectContext();
    auto* const disperseDistance = context->GetValue<float>("disperse distance");
    if (!disperseDistance)
        return false;

    disperseDistance->Set(distance);

    return true;
}

bool IsAllowedCombatCommand(std::string const& command)
{
    std::string const normalized = ToUpper(Trim(command));

    static std::set<std::string> const allowed =
    {
        "CO +FOCUS",
        "CO -FOCUS",
        "CO +DPS ASSIST",
        "CO -DPS ASSIST",
        "CO +AOE",
        "CO -AOE",
        "CO +DPS AOE",
        "CO -DPS AOE",
        "CO +TANK ASSIST",
        "CO -TANK ASSIST",
        "CO +AVOID AOE",
        "CO -AVOID AOE",
        "CO +SAVE MANA",
        "CO -SAVE MANA",
        "CO +THREAT",
        "CO -THREAT",
        "CO +BEHIND",
        "CO -BEHIND",
        "CO +WAIT FOR ATTACK",
        "CO -WAIT FOR ATTACK"
    };

    if (allowed.find(normalized) != allowed.end())
        return true;

    static std::string const waitPrefix = "WAIT FOR ATTACK TIME ";
    if (normalized.rfind(waitPrefix, 0) != 0)
        return false;

    std::string const value = Trim(normalized.substr(waitPrefix.size()));
    if (value.empty())
        return false;

    uint32 seconds = 0;
    for (char c : value)
    {
        if (!std::isdigit(static_cast<unsigned char>(c)))
            return false;

        seconds = (seconds * 10) + static_cast<uint32>(c - '0');
        if (seconds > 60)
            return false;
    }

    return true;
}

std::string NormalizeCombatCommand(std::string const& command)
{
    std::string const trimmed = Trim(command);
    std::string const normalized = ToUpper(trimmed);

    // Backward compatibility with the first addon patch.
    // Playerbots exposes the strategy as "aoe", not "dps aoe".
    if (normalized == "CO +DPS AOE")
        return "co +aoe";

    if (normalized == "CO -DPS AOE")
        return "co -aoe";

    return trimmed;
}

std::string NormalizePositionCommand(std::string const& command)
{
    std::string normalized = Trim(command);
    std::transform(normalized.begin(), normalized.end(), normalized.begin(), [](unsigned char c)
    {
        return static_cast<char>(std::tolower(c));
    });

    if (normalized == "disperse disable")
        return normalized;

    std::string const prefix = "disperse set ";
    if (normalized.rfind(prefix, 0) != 0)
        return "";

    std::string const valueText = Trim(normalized.substr(prefix.size()));
    if (valueText.empty())
        return "";

    char* end = nullptr;
    double const value = std::strtod(valueText.c_str(), &end);
    if (!end || *end != '\0' || !std::isfinite(value) || value <= 0.0 || value > 100.0)
        return "";

    std::ostringstream out;
    out << "disperse set " << value;
    return out.str();
}

std::string NormalizeLootCommand(std::string const& command)
{
    std::string normalized = Trim(command);
    std::transform(normalized.begin(), normalized.end(), normalized.begin(), [](unsigned char c)
    {
        return static_cast<char>(std::tolower(c));
    });

    return normalized;
}

bool IsAllowedLootCommand(std::string const& command)
{
    static std::set<std::string> const allowed =
    {
        "nc +loot",
        "nc -loot",
        "ll all",
        "ll normal",
        "ll gray",
        "ll disenchant"
    };

    return allowed.find(Trim(command)) != allowed.end();
}

bool BotMatchesRTIScope(Player* requester, Player* bot, std::string const& scope, std::string const& target)
{
    if (!requester || !bot)
        return false;

    if (scope == "ALL")
        return true;

    if (scope == "BOT")
        return bot->GetName() == target;

    if (scope == "GROUP")
    {
        uint32 groupNumber = 0;
        if (!TryParseUint32Field(target, 1, 8, groupNumber))
            return false;

        Group* const group = requester->GetGroup();
        if (!group || bot->GetGroup() != group)
            return false;

        return group->GetMemberGroup(bot->GetGUID()) == groupNumber - 1;
    }

    return false;
}

bool BotMatchesCombatScope(Player* requester, Player* bot, std::string const& scope, std::string const& target)
{
    if (!requester || !bot)
        return false;

    if (scope == "ALL")
        return true;

    if (scope == "RAID")
    {
        Group* const group = requester->GetGroup();
        return group && group->isRaidGroup() && bot->GetGroup() == group;
    }

    if (scope == "GROUP" || scope == "PARTY")
    {
        if (!target.empty())
            return BotMatchesRTIScope(requester, bot, "GROUP", target);

        Group* const group = requester->GetGroup();
        if (!group)
            return false;

        return bot->GetGroup() == group;
    }

    return BotMatchesRTIScope(requester, bot, scope, target);
}

struct StrategyMutationOperation
{
    bool enable = false;
    std::string name;
};

struct StrategyMutationRateState
{
    std::deque<std::chrono::steady_clock::time_point> requests;
};

std::map<std::string, StrategyMutationRateState> sStrategyMutationRateStates;

bool IsValidStrategyName(std::string const& name)
{
    if (name.empty() || name.size() > kMaxStrategyNameLength || name != Trim(name))
        return false;

    for (unsigned char const c : name)
    {
        if (!std::isalnum(c) && c != ' ' && c != '-' && c != '_' && c != '\'')
            return false;
    }

    return true;
}

bool TryNormalizeStrategyChanges(
    std::string const& value,
    std::string& normalized,
    std::vector<StrategyMutationOperation>& operations,
    std::string& reason)
{
    normalized.clear();
    operations.clear();
    reason.clear();

    std::string const changes = Trim(value);
    if (changes.empty() || changes.size() > kMaxCommandLength)
    {
        reason = "BAD_CHANGES";
        return false;
    }

    std::size_t start = 0;
    while (true)
    {
        std::size_t const separator = changes.find(',', start);
        std::string const rawOperation =
            separator == std::string::npos ? changes.substr(start) : changes.substr(start, separator - start);
        std::string const operation = Trim(rawOperation);

        if (operation.size() < 2 || (operation[0] != '+' && operation[0] != '-'))
        {
            reason = "BAD_OPERATION";
            return false;
        }

        std::string const name = ToLower(Trim(operation.substr(1)));
        if (!IsValidStrategyName(name))
        {
            reason = "BAD_STRATEGY";
            return false;
        }

        operations.push_back({operation[0] == '+', name});
        if (operations.size() > kMaxStrategyOperations)
        {
            reason = "TOO_MANY_OPERATIONS";
            return false;
        }

        if (!normalized.empty())
            normalized.push_back(',');
        normalized.push_back(operation[0]);
        normalized += name;

        if (separator == std::string::npos)
            break;

        start = separator + 1;
    }

    if (operations.empty())
    {
        reason = "BAD_CHANGES";
        return false;
    }

    reason = "OK";
    return true;
}

// MB_FOLLOW_STAY_ORDER_V1_BEGIN
struct GroupOrderRateState
{
    std::deque<std::chrono::steady_clock::time_point> requests;
    std::deque<std::pair<std::string, std::chrono::steady_clock::time_point>> recentTokens;
};

std::map<std::string, GroupOrderRateState> sGroupOrderRateStates;

bool ConsumeGroupOrderRateLimit(Player* requester)
{
    if (!requester)
        return false;

    std::chrono::steady_clock::time_point const now = std::chrono::steady_clock::now();
    std::string const key = requester->GetName();
    auto stateIt = sGroupOrderRateStates.find(key);

    if (stateIt == sGroupOrderRateStates.end())
    {
        if (sGroupOrderRateStates.size() >= kGroupOrderMaxRequesterStates)
        {
            for (auto it = sGroupOrderRateStates.begin(); it != sGroupOrderRateStates.end();)
            {
                while (!it->second.requests.empty() && now - it->second.requests.front() >= kGroupOrderRateWindow)
                    it->second.requests.pop_front();
                while (!it->second.recentTokens.empty() && now - it->second.recentTokens.front().second >= kGroupOrderReplayTtl)
                    it->second.recentTokens.pop_front();

                if (it->second.requests.empty() && it->second.recentTokens.empty())
                    it = sGroupOrderRateStates.erase(it);
                else
                    ++it;
            }
        }

        if (sGroupOrderRateStates.size() >= kGroupOrderMaxRequesterStates)
            return false;

        stateIt = sGroupOrderRateStates.emplace(key, GroupOrderRateState{}).first;
    }

    GroupOrderRateState& state = stateIt->second;
    while (!state.requests.empty() && now - state.requests.front() >= kGroupOrderRateWindow)
        state.requests.pop_front();

    if (state.requests.size() >= kGroupOrderRateLimit)
        return false;

    state.requests.push_back(now);
    return true;
}

bool RegisterGroupOrderToken(Player* requester, std::string const& token)
{
    if (!requester || !IsValidRequestToken(token))
        return false;

    std::chrono::steady_clock::time_point const now = std::chrono::steady_clock::now();
    std::string const key = requester->GetName();
    auto stateIt = sGroupOrderRateStates.find(key);
    if (stateIt == sGroupOrderRateStates.end())
        return false;

    GroupOrderRateState& state = stateIt->second;
    while (!state.recentTokens.empty() && now - state.recentTokens.front().second >= kGroupOrderReplayTtl)
        state.recentTokens.pop_front();

    for (auto const& entry : state.recentTokens)
        if (entry.first == token)
            return false;

    state.recentTokens.push_back({token, now});
    while (state.recentTokens.size() > kGroupOrderMaxRecentTokens)
        state.recentTokens.pop_front();

    return true;
}

bool ApplyNativeGroupOrder(Player* requester, Player* bot, bool follow)
{
    if (!requester || !bot || !requester->IsInWorld() || !bot->IsInWorld())
        return false;

    PlayerbotAI* const botAI = GetBotAI(bot);
    if (!botAI || !botAI->GetSecurity() ||
        !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
    {
        return false;
    }

    std::string const actionName = follow ? "follow chat shortcut" : "stay chat shortcut";
    SetPlayerbotFeedbackRoute(botAI, requester, true);
    bool const executed = botAI->DoSpecificAction(actionName, Event(actionName, "", requester), true);
    SetPlayerbotFeedbackRoute(botAI, requester, false);
    if (!executed)
        return false;

    if (follow)
    {
        return botAI->HasStrategy("follow", BOT_STATE_NON_COMBAT) &&
            !botAI->HasStrategy("follow", BOT_STATE_COMBAT) &&
            !botAI->HasStrategy("stay", BOT_STATE_COMBAT);
    }

    return botAI->HasStrategy("stay", BOT_STATE_NON_COMBAT) &&
        botAI->HasStrategy("stay", BOT_STATE_COMBAT) &&
        !botAI->HasStrategy("follow", BOT_STATE_COMBAT);
}

void SendGroupOrderAck(
    Player* requester,
    ChatMsg replyType,
    char const* opcode,
    std::string const& requestToken,
    uint32 matched,
    uint32 succeeded,
    uint32 failed,
    std::string const& reason)
{
    std::ostringstream payload;
    payload << requestToken
        << kFieldSeparator << matched
        << kFieldSeparator << succeeded
        << kFieldSeparator << failed
        << kFieldSeparator << reason;
    SendAddonPacket(requester, replyType, opcode, payload.str());
}

void RunGroupOrderCommand(
    Player* requester,
    ChatMsg replyType,
    std::string const& requestToken,
    bool follow)
{
    char const* const ackOpcode = follow ? "FOLLOW_ORDER_ACK" : "STAY_ORDER_ACK";
    std::string const token = Trim(requestToken);

    if (!requester || !IsValidRequestToken(token))
    {
        SendGroupOrderAck(requester, replyType, ackOpcode, token, 0, 0, 0, "BAD_TOKEN");
        return;
    }

    if (!ConsumeGroupOrderRateLimit(requester))
    {
        SendGroupOrderAck(requester, replyType, ackOpcode, token, 0, 0, 0, "RATE_LIMIT");
        return;
    }

    if (!RegisterGroupOrderToken(requester, token))
    {
        SendGroupOrderAck(requester, replyType, ackOpcode, token, 0, 0, 0, "REPLAY");
        return;
    }

    Group* const requesterGroup = requester->GetGroup();
    if (!requesterGroup)
    {
        SendGroupOrderAck(requester, replyType, ackOpcode, token, 0, 0, 0, "NO_GROUP");
        return;
    }

    uint32 matched = 0;
    uint32 succeeded = 0;
    uint32 failed = 0;
    bool limitExceeded = false;

    for (Player* const bot : GetBridgeVisibleBots(requester))
    {
        if (!bot || bot->GetGroup() != requesterGroup)
            continue;

        if (matched >= kGroupOrderMaxMatchedBots)
        {
            limitExceeded = true;
            break;
        }

        ++matched;
        if (ApplyNativeGroupOrder(requester, bot, follow))
            ++succeeded;
        else
            ++failed;
    }

    std::string reason = "OK";
    if (limitExceeded)
        reason = "BOT_LIMIT";
    else if (matched == 0)
        reason = "NO_BOTS";
    else if (failed == 0)
        reason = "OK";
    else if (succeeded > 0)
        reason = "PARTIAL";
    else
        reason = "FAILED";

    SendGroupOrderAck(requester, replyType, ackOpcode, token, matched, succeeded, failed, reason);
}

void RunFollowOrderCommand(Player* requester, ChatMsg replyType, std::string const& requestToken)
{
    RunGroupOrderCommand(requester, replyType, requestToken, true);
}

void RunStayOrderCommand(Player* requester, ChatMsg replyType, std::string const& requestToken)
{
    RunGroupOrderCommand(requester, replyType, requestToken, false);
}
// MB_FOLLOW_STAY_ORDER_V1_END
// MB_GRIND_ORDER_V1_BEGIN
void EndSupersededTravel(PlayerbotAI* botAI)
{
#if __has_include("GoTravelValue.h")
    // Keep the new order's strategies instead of restoring the pre-trip follow state.
    if (GoTravel::IsActive(botAI))
        GoTravel::End(botAI, false);
#else
    (void)botAI;
#endif
}

bool ApplyNativeGrindOrder(Player* requester, Player* bot)
{
    if (!requester || !bot || !requester->IsInWorld() || !bot->IsInWorld())
        return false;

    PlayerbotAI* const botAI = GetBotAI(bot);
    if (!botAI || !botAI->GetSecurity() ||
        !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
    {
        return false;
    }

    std::string const actionName = "grind chat shortcut";
    SetPlayerbotFeedbackRoute(botAI, requester, true);
    bool const executed = botAI->DoSpecificAction(actionName, Event(actionName, "", requester), true);
    SetPlayerbotFeedbackRoute(botAI, requester, false);
    if (!executed)
        return false;

    if (!botAI->HasStrategy("grind", BOT_STATE_NON_COMBAT) ||
        botAI->HasStrategy("passive", BOT_STATE_NON_COMBAT) ||
        botAI->HasStrategy("stay", BOT_STATE_NON_COMBAT))
        return false;

    EndSupersededTravel(botAI);
    return true;
}

void RunGrindOrderCommand(
    Player* requester,
    ChatMsg replyType,
    std::string const& requestToken)
{
    char const* const ackOpcode = "GRIND_ORDER_ACK";
    std::string const token = Trim(requestToken);

    if (!requester || !IsValidRequestToken(token))
    {
        SendGroupOrderAck(requester, replyType, ackOpcode, token, 0, 0, 0, "BAD_TOKEN");
        return;
    }

    if (!ConsumeGroupOrderRateLimit(requester))
    {
        SendGroupOrderAck(requester, replyType, ackOpcode, token, 0, 0, 0, "RATE_LIMIT");
        return;
    }

    if (!RegisterGroupOrderToken(requester, token))
    {
        SendGroupOrderAck(requester, replyType, ackOpcode, token, 0, 0, 0, "REPLAY");
        return;
    }

    Group* const requesterGroup = requester->GetGroup();
    if (!requesterGroup)
    {
        SendGroupOrderAck(requester, replyType, ackOpcode, token, 0, 0, 0, "NO_GROUP");
        return;
    }

    uint32 matched = 0;
    uint32 succeeded = 0;
    uint32 failed = 0;
    bool limitExceeded = false;

    for (Player* const bot : GetBridgeVisibleBots(requester))
    {
        if (!bot || bot->GetGroup() != requesterGroup)
            continue;

        if (matched >= kGroupOrderMaxMatchedBots)
        {
            limitExceeded = true;
            break;
        }

        ++matched;
        if (ApplyNativeGrindOrder(requester, bot))
            ++succeeded;
        else
            ++failed;
    }

    std::string reason = "OK";
    if (limitExceeded)
        reason = "BOT_LIMIT";
    else if (matched == 0)
        reason = "NO_BOTS";
    else if (failed == 0)
        reason = "OK";
    else if (succeeded > 0)
        reason = "PARTIAL";
    else
        reason = "FAILED";

    SendGroupOrderAck(requester, replyType, ackOpcode, token, matched, succeeded, failed, reason);
}
// MB_GRIND_ORDER_V1_END
// MB_HUNTER_PET_CONTROL_V1_BEGIN
bool IsAllowedHunterPetControlAction(std::string const& action)
{
    return action == "AGGRESSIVE" ||
        action == "DEFENSIVE" ||
        action == "PASSIVE" ||
        action == "STANCE" ||
        action == "ATTACK" ||
        action == "FOLLOW" ||
        action == "STAY";
}

std::vector<Creature*> GetHunterPetControlTargets(Player* bot)
{
    std::vector<Creature*> targets;
    if (!bot)
        return targets;

    Pet* const pet = bot->GetPet();
    if (pet)
        targets.push_back(pet);

    for (Unit::ControlSet::const_iterator it = bot->m_Controlled.begin(); it != bot->m_Controlled.end(); ++it)
    {
        Creature* const creature = (*it) ? (*it)->ToCreature() : nullptr;
        if (!creature || creature == pet || creature->IsTotem())
            continue;

        targets.push_back(creature);
    }

    return targets;
}

std::string GetHunterPetReactState(std::vector<Creature*> const& targets)
{
    std::string result;

    for (Creature* const target : targets)
    {
        if (!target)
            continue;

        std::string current = "UNKNOWN";
        switch (target->GetReactState())
        {
            case REACT_AGGRESSIVE:
                current = "AGGRESSIVE";
                break;
            case REACT_DEFENSIVE:
                current = "DEFENSIVE";
                break;
            case REACT_PASSIVE:
                current = "PASSIVE";
                break;
            default:
                current = "UNKNOWN";
                break;
        }

        if (result.empty())
            result = current;
        else if (result != current)
            return "MIXED";
    }

    return result.empty() ? "NONE" : result;
}

bool HasAliveHunterPetControlTarget(std::vector<Creature*> const& targets)
{
    for (Creature* const target : targets)
        if (target && target->IsAlive())
            return true;

    return false;
}

bool ResolveHunterPetControlBot(
    Player* requester,
    std::string const& botName,
    Player*& bot,
    PlayerbotAI*& botAI,
    std::string& reason)
{
    bot = FindBotByName(requester, botName);
    botAI = nullptr;

    if (!requester || !bot || bot == requester)
    {
        reason = "NO_BOT";
        return false;
    }

    if (!requester->GetSession() || !bot->GetSession() ||
        !requester->IsInWorld() || !bot->IsInWorld())
    {
        reason = "NOT_IN_WORLD";
        return false;
    }

    if (requester->GetMapId() != bot->GetMapId())
    {
        reason = "MAP_MISMATCH";
        return false;
    }

    if (!IsBotMasteredByRequester(requester, bot) && !IsBotInRequesterGroup(requester, bot))
    {
        reason = "NOT_ALLOWED";
        return false;
    }

    if (bot->getClass() != CLASS_HUNTER)
    {
        reason = "NOT_HUNTER";
        return false;
    }

    botAI = GetBotAI(bot);
    if (!botAI || !botAI->GetSecurity() ||
        !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
    {
        reason = "NO_AI";
        return false;
    }

    reason = "OK";
    return true;
}

bool ApplyHunterPetControl(
    Player* requester,
    Player* bot,
    PlayerbotAI* botAI,
    std::string const& action,
    std::string& stance,
    std::string& reason)
{
    std::vector<Creature*> const targets = GetHunterPetControlTargets(bot);
    stance = GetHunterPetReactState(targets);

    if (targets.empty())
    {
        reason = "NO_PET";
        return false;
    }

    if (action == "STANCE")
    {
        reason = "OK";
        return true;
    }

    if (action == "AGGRESSIVE" || action == "DEFENSIVE" || action == "PASSIVE")
    {
        ReactStates react = REACT_DEFENSIVE;
        if (action == "AGGRESSIVE")
            react = REACT_AGGRESSIVE;
        else if (action == "PASSIVE")
            react = REACT_PASSIVE;

        for (Creature* const target : targets)
        {
            if (!target)
                continue;

            target->SetReactState(react);
            if (CharmInfo* const charmInfo = target->GetCharmInfo())
                charmInfo->SetPlayerReactState(react);
        }

        stance = action;
        reason = "OK";
        return true;
    }

    if (!HasAliveHunterPetControlTarget(targets))
    {
        reason = "PET_DEAD";
        return false;
    }

    if (action == "FOLLOW")
    {
        botAI->PetFollow();
        stance = GetHunterPetReactState(targets);
        reason = "OK";
        return true;
    }

    if (action == "STAY")
    {
        for (Creature* const target : targets)
        {
            if (!target || !target->IsAlive())
                continue;

            bool const controlledMotion =
                target->GetMotionMaster()->GetMotionSlotType(MOTION_SLOT_CONTROLLED) != NULL_MOTION_TYPE;
            if (!controlledMotion)
            {
                target->StopMovingOnCurrentPos();
                target->GetMotionMaster()->Clear(false);
                target->GetMotionMaster()->MoveIdle();
            }

            if (CharmInfo* const charmInfo = target->GetCharmInfo())
            {
                charmInfo->SetCommandState(COMMAND_STAY);
                charmInfo->SetIsCommandAttack(false);
                charmInfo->SetIsCommandFollow(false);
                charmInfo->SetIsFollowing(false);
                charmInfo->SetIsReturning(false);
                charmInfo->SetIsAtStay(!controlledMotion);
                charmInfo->SaveStayPosition(controlledMotion);

                if (Pet* const pet = target->ToPet())
                    pet->ClearCastWhenWillAvailable();

                charmInfo->SetForcedSpell(0);
                charmInfo->SetForcedTargetGUID();
            }
        }

        stance = GetHunterPetReactState(targets);
        reason = "OK";
        return true;
    }

    if (action == "ATTACK")
    {
        ObjectGuid const targetGuid = requester->GetTarget();
        if (!targetGuid)
        {
            reason = "NO_TARGET";
            return false;
        }

        Unit* const targetUnit = botAI->GetUnit(targetGuid);
        if (!targetUnit || !targetUnit->IsInWorld())
        {
            reason = "NO_TARGET";
            return false;
        }

        if (!targetUnit->IsAlive())
        {
            reason = "TARGET_DEAD";
            return false;
        }

        if (!bot->IsValidAttackTarget(targetUnit))
        {
            reason = "INVALID_TARGET";
            return false;
        }

        if (sPlayerbotAIConfig.IsPvpProhibited(bot->GetZoneId(), bot->GetAreaId()) &&
            (targetUnit->IsPlayer() || targetUnit->IsPet()) &&
            (!bot->duel || bot->duel->Opponent != targetUnit))
        {
            reason = "PVP_PROHIBITED";
            return false;
        }

        bool didAttack = false;
        for (Creature* const petCreature : targets)
        {
            if (!petCreature || !petCreature->IsAlive())
                continue;

            CharmInfo* const charmInfo = petCreature->GetCharmInfo();
            if (!charmInfo)
                continue;

            petCreature->ClearUnitState(UNIT_STATE_FOLLOW);
            if (petCreature->GetVictim() != targetUnit ||
                (petCreature->GetVictim() == targetUnit && !charmInfo->IsCommandAttack()))
            {
                if (petCreature->GetVictim())
                    petCreature->AttackStop();

                charmInfo->SetIsCommandAttack(true);
                charmInfo->SetIsAtStay(false);
                charmInfo->SetIsFollowing(false);
                charmInfo->SetIsCommandFollow(false);
                charmInfo->SetIsReturning(false);

                if (petCreature->IsAIEnabled)
                    petCreature->AI()->AttackStart(targetUnit);
                else
                    petCreature->Attack(targetUnit, true);

                didAttack = true;
            }
        }

        stance = GetHunterPetReactState(targets);
        reason = didAttack ? "OK" : "FAILED";
        return didAttack;
    }

    reason = "BAD_ACTION";
    return false;
}

void SendHunterPetControlAck(
    Player* requester,
    ChatMsg replyType,
    std::string const& requestToken,
    std::string const& botName,
    std::string const& action,
    std::string const& stance,
    std::string const& reason)
{
    std::ostringstream payload;
    payload << requestToken
        << kFieldSeparator << UrlEncodeField(botName)
        << kFieldSeparator << action
        << kFieldSeparator << stance
        << kFieldSeparator << reason;

    SendAddonPacket(requester, replyType, "HUNTER_PET_CONTROL_ACK", payload.str());
}

void RunHunterPetControlCommand(
    Player* requester,
    ChatMsg replyType,
    std::string const& botNameValue,
    std::string const& requestToken,
    std::string const& actionValue)
{
    std::string const token = Trim(requestToken);
    std::string const botName = Trim(botNameValue);
    std::string const action = ToUpper(Trim(actionValue));

    if (!requester)
        return;

    if (!IsValidRequestToken(token))
    {
        SendHunterPetControlAck(requester, replyType, token, botName, action, "NONE", "BAD_TOKEN");
        return;
    }

    if (botName.empty() || !IsAllowedHunterPetControlAction(action))
    {
        SendHunterPetControlAck(
            requester, replyType, token, botName, action, "NONE",
            botName.empty() ? "BAD_BOT" : "BAD_ACTION");
        return;
    }

    if (!ConsumeGroupOrderRateLimit(requester))
    {
        SendHunterPetControlAck(requester, replyType, token, botName, action, "NONE", "RATE_LIMIT");
        return;
    }

    if (!RegisterGroupOrderToken(requester, token))
    {
        SendHunterPetControlAck(requester, replyType, token, botName, action, "NONE", "REPLAY");
        return;
    }

    Player* bot = nullptr;
    PlayerbotAI* botAI = nullptr;
    std::string reason;
    if (!ResolveHunterPetControlBot(requester, botName, bot, botAI, reason))
    {
        SendHunterPetControlAck(requester, replyType, token, botName, action, "NONE", reason);
        return;
    }

    std::string stance = "NONE";
    bool const ok = ApplyHunterPetControl(requester, bot, botAI, action, stance, reason);
    if (!ok && reason == "OK")
        reason = "FAILED";

    SendHunterPetControlAck(requester, replyType, token, botName, action, stance, reason);
}
// MB_HUNTER_PET_CONTROL_V1_END
// MB_HUNTER_PET_MANAGE_V1_BEGIN
bool IsAllowedHunterPetManageAction(std::string const& action)
{
    return action == "TAME_ID" ||
        action == "TAME_FAMILY" ||
        action == "RENAME" ||
        action == "ABANDON" ||
        action == "DISMISS" ||
        action == "CALL";
}

bool HunterPetManageHasBeastMastery(Player* bot)
{
    return bot && bot->HasAura(53270);
}

bool CreateManagedHunterPet(
    Player* bot,
    uint32 creatureEntry,
    uint32& resultEntry,
    std::string& resultName,
    std::string& reason)
{
    if (!bot || bot->getClass() != CLASS_HUNTER || bot->GetLevel() < 10)
    {
        reason = "LEVEL_TOO_LOW";
        return false;
    }

    CreatureTemplate const* const creature = sObjectMgr->GetCreatureTemplate(creatureEntry);
    if (!creature)
    {
        reason = "CREATURE_NOT_FOUND";
        return false;
    }

    if (bot->GetPetStable() && bot->GetPetStable()->CurrentPet)
    {
        bot->RemovePet(nullptr, PET_SAVE_AS_CURRENT);
        bot->RemovePet(nullptr, PET_SAVE_NOT_IN_SLOT);
    }
    if (bot->GetPetStable() && bot->GetPetStable()->GetUnslottedHunterPet())
    {
        bot->GetPetStable()->UnslottedPets.clear();
        bot->RemovePet(nullptr, PET_SAVE_AS_CURRENT);
        bot->RemovePet(nullptr, PET_SAVE_NOT_IN_SLOT);
    }

    Pet* const pet = bot->CreateTamedPetFrom(creatureEntry, 0);
    if (!pet)
    {
        reason = "CREATE_FAILED";
        return false;
    }

    pet->SetUInt32Value(UNIT_FIELD_LEVEL, bot->GetLevel() - 1);
    pet->GetMap()->AddToMap(pet->ToCreature());
    pet->SetUInt32Value(UNIT_FIELD_LEVEL, bot->GetLevel());
    bot->SetMinion(pet, true);
    pet->InitTalentForLevel();
    pet->SavePetToDB(PET_SAVE_AS_CURRENT);
    bot->PetSpellInitialize();
    pet->InitStatsForLevel(bot->GetLevel());
    pet->SetLevel(bot->GetLevel());
    pet->SetPower(POWER_HAPPINESS, pet->GetMaxPower(Powers(POWER_HAPPINESS)));
    pet->SetHealth(pet->GetMaxHealth());

    resultEntry = creature->Entry;
    resultName = creature->Name;
    reason = "OK";
    return true;
}

void RestoreHunterPetAutoCallStrategy(Player* bot, PlayerbotAI* botAI)
{
    if (!bot || !botAI)
        return;

    std::string const botKey = bot->GetName();
    auto const itr = gHunterPetDismissedStrategyRestore.find(botKey);
    if (itr == gHunterPetDismissedStrategyRestore.end())
        return;

    if (!botAI->HasStrategy("pet", BOT_STATE_NON_COMBAT))
        botAI->ChangeStrategy("+pet", BOT_STATE_NON_COMBAT);

    gHunterPetDismissedStrategyRestore.erase(itr);
}

bool ApplyHunterPetManage(
    Player* bot,
    PlayerbotAI* botAI,
    std::string const& action,
    std::string const& argument,
    uint32& resultEntry,
    std::string& resultName,
    std::string& reason)
{
    resultEntry = 0;
    resultName.clear();

    if (!bot || !botAI)
    {
        reason = "NO_AI";
        return false;
    }

    if (action == "TAME_ID")
    {
        uint32 creatureEntry = 0;
        if (!TryParseUint32Field(Trim(argument), 1, std::numeric_limits<uint32>::max(), creatureEntry))
        {
            reason = "BAD_ARGUMENT";
            return false;
        }

        CreatureTemplate const* const creature = sObjectMgr->GetCreatureTemplate(creatureEntry);
        if (!creature)
        {
            reason = "CREATURE_NOT_FOUND";
            return false;
        }
        if (!creature->IsTameable(true))
        {
            reason = "NOT_TAMEABLE";
            return false;
        }
        if (creature->IsExotic() && !HunterPetManageHasBeastMastery(bot))
        {
            reason = "EXOTIC_REQUIRES_BEAST_MASTERY";
            return false;
        }
        if (!creature->IsTameable(bot->CanTameExoticPets()))
        {
            reason = "NOT_TAMEABLE";
            return false;
        }

        return CreateManagedHunterPet(bot, creature->Entry, resultEntry, resultName, reason);
    }

    if (action == "TAME_FAMILY")
    {
        uint32 familyId = 0;
        if (!TryParseUint32Field(Trim(argument), 1, std::numeric_limits<uint32>::max(), familyId))
        {
            reason = "BAD_ARGUMENT";
            return false;
        }

        CreatureTemplateContainer const* const creatures = sObjectMgr->GetCreatureTemplates();
        std::vector<CreatureTemplate const*> candidates;
        bool foundExotic = false;

        for (auto itr = creatures->begin(); itr != creatures->end(); ++itr)
        {
            CreatureTemplate const& creature = itr->second;
            if (creature.family != familyId || !creature.IsTameable(true))
                continue;

            if (creature.IsExotic())
            {
                foundExotic = true;
                if (!HunterPetManageHasBeastMastery(bot))
                    continue;
            }

            if (!creature.IsTameable(bot->CanTameExoticPets()))
                continue;

            candidates.push_back(&creature);
        }

        if (candidates.empty())
        {
            reason = foundExotic && !HunterPetManageHasBeastMastery(bot)
                ? "EXOTIC_REQUIRES_BEAST_MASTERY"
                : "FAMILY_NOT_FOUND";
            return false;
        }

        std::random_device rd;
        std::mt19937 gen(rd());
        std::uniform_int_distribution<std::size_t> dis(0, candidates.size() - 1);
        CreatureTemplate const* const selected = candidates[dis(gen)];
        return CreateManagedHunterPet(bot, selected->Entry, resultEntry, resultName, reason);
    }

    if (action == "RENAME")
    {
        Pet* const pet = bot->GetPet();
        if (!pet)
        {
            reason = "NO_PET";
            return false;
        }

        if (argument.empty() || argument.length() > 12)
        {
            reason = "BAD_NAME";
            return false;
        }

        for (char const c : argument)
        {
            if (!std::isalpha(static_cast<unsigned char>(c)))
            {
                reason = "BAD_NAME";
                return false;
            }
        }

        std::string normalized = argument;
        normalized[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(normalized[0])));
        for (std::size_t i = 1; i < normalized.size(); ++i)
            normalized[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(normalized[i])));

        if (sObjectMgr->IsReservedName(normalized))
        {
            reason = "RESERVED_NAME";
            return false;
        }

        resultEntry = pet->GetEntry();
        resultName = normalized;
        pet->SetName(normalized);
        pet->SavePetToDB(PET_SAVE_AS_CURRENT);
        bot->GetSession()->SendPetNameQuery(pet->GetGUID(), pet->GetEntry());
        bot->RemovePet(nullptr, PET_SAVE_AS_CURRENT, true);

        constexpr uint32 SPELL_CALL_PET = 883;
        if (bot->HasSpell(SPELL_CALL_PET))
            bot->CastSpell(bot, SPELL_CALL_PET, true);

        reason = "OK";
        return true;
    }

    if (action == "DISMISS")
    {
        Pet* const pet = bot->GetPet();
        std::string const botKey = bot->GetName();

        if (!pet)
        {
            if (!bot->GetPetStable() || !bot->GetPetStable()->CurrentPet)
            {
                reason = "NO_PET";
                return false;
            }

            if (botAI->HasStrategy("pet", BOT_STATE_NON_COMBAT))
            {
                botAI->ChangeStrategy("-pet", BOT_STATE_NON_COMBAT);
                gHunterPetDismissedStrategyRestore.insert(botKey);
            }

            reason = "OK";
            return true;
        }

        if (pet->getPetType() != HUNTER_PET)
        {
            reason = "NOT_HUNTER_PET";
            return false;
        }

        resultEntry = pet->GetEntry();
        resultName = pet->GetName();

        bool const strategyWasEnabled = botAI->HasStrategy("pet", BOT_STATE_NON_COMBAT);
        if (strategyWasEnabled)
        {
            botAI->ChangeStrategy("-pet", BOT_STATE_NON_COMBAT);
            gHunterPetDismissedStrategyRestore.insert(botKey);
        }

        bot->RemovePet(nullptr, PET_SAVE_AS_CURRENT, true);
        if (bot->GetPet())
        {
            if (strategyWasEnabled)
                RestoreHunterPetAutoCallStrategy(bot, botAI);

            reason = "FAILED";
            return false;
        }

        reason = "OK";
        return true;
    }

    if (action == "CALL")
    {
        if (Pet* const pet = bot->GetPet())
        {
            if (pet->getPetType() != HUNTER_PET)
            {
                reason = "NOT_HUNTER_PET";
                return false;
            }

            resultEntry = pet->GetEntry();
            resultName = pet->GetName();
            reason = "OK";
            return true;
        }

        if (!bot->GetPetStable() || !bot->GetPetStable()->CurrentPet)
        {
            reason = "NO_PET";
            return false;
        }

        constexpr uint32 SPELL_CALL_PET = 883;
        if (!bot->HasSpell(SPELL_CALL_PET))
        {
            reason = "FAILED";
            return false;
        }

        bot->CastSpell(bot, SPELL_CALL_PET, true);

        if (Pet* const calledPet = bot->GetPet())
        {
            resultEntry = calledPet->GetEntry();
            resultName = calledPet->GetName();
        }

        reason = "OK";
        return true;
    }

    if (action == "ABANDON")
    {
        Pet* const pet = bot->GetPet();
        if (!pet)
        {
            reason = "NO_PET";
            return false;
        }
        if (pet->getPetType() != HUNTER_PET)
        {
            reason = "NOT_HUNTER_PET";
            return false;
        }

        resultEntry = pet->GetEntry();
        resultName = pet->GetName();
        bot->RemovePet(pet, PET_SAVE_AS_DELETED);
        reason = "OK";
        return true;
    }

    reason = "BAD_ACTION";
    return false;
}

void SendHunterPetManageAck(
    Player* requester,
    ChatMsg replyType,
    std::string const& requestToken,
    std::string const& botName,
    std::string const& action,
    uint32 resultEntry,
    std::string const& resultName,
    std::string const& reason)
{
    std::ostringstream payload;
    payload << requestToken
        << kFieldSeparator << UrlEncodeField(botName)
        << kFieldSeparator << action
        << kFieldSeparator << resultEntry
        << kFieldSeparator << UrlEncodeField(resultName)
        << kFieldSeparator << reason;

    SendAddonPacket(requester, replyType, "HUNTER_PET_MANAGE_ACK", payload.str());
}

void RunHunterPetManageCommand(
    Player* requester,
    ChatMsg replyType,
    std::string const& botNameValue,
    std::string const& requestToken,
    std::string const& actionValue,
    std::string const& argumentValue)
{
    std::string const token = Trim(requestToken);
    std::string const botName = Trim(botNameValue);
    std::string const action = ToUpper(Trim(actionValue));
    std::string const argument = argumentValue;

    if (!requester)
        return;

    if (!IsValidRequestToken(token))
    {
        SendHunterPetManageAck(requester, replyType, token, botName, action, 0, "", "BAD_TOKEN");
        return;
    }

    if (botName.empty() || !IsAllowedHunterPetManageAction(action))
    {
        SendHunterPetManageAck(
            requester, replyType, token, botName, action, 0, "",
            botName.empty() ? "BAD_BOT" : "BAD_ACTION");
        return;
    }

    if ((action == "TAME_ID" || action == "TAME_FAMILY" || action == "RENAME") && argument.empty())
    {
        SendHunterPetManageAck(requester, replyType, token, botName, action, 0, "", "BAD_ARGUMENT");
        return;
    }
    if ((action == "ABANDON" || action == "DISMISS" || action == "CALL") && !argument.empty())
    {
        SendHunterPetManageAck(requester, replyType, token, botName, action, 0, "", "BAD_ARGUMENT");
        return;
    }

    if (!ConsumeGroupOrderRateLimit(requester))
    {
        SendHunterPetManageAck(requester, replyType, token, botName, action, 0, "", "RATE_LIMIT");
        return;
    }

    if (!RegisterGroupOrderToken(requester, token))
    {
        SendHunterPetManageAck(requester, replyType, token, botName, action, 0, "", "REPLAY");
        return;
    }

    Player* bot = nullptr;
    PlayerbotAI* botAI = nullptr;
    std::string reason;
    if (!ResolveHunterPetControlBot(requester, botName, bot, botAI, reason))
    {
        SendHunterPetManageAck(requester, replyType, token, botName, action, 0, "", reason);
        return;
    }

    uint32 resultEntry = 0;
    std::string resultName;
    bool const ok = ApplyHunterPetManage(bot, botAI, action, argument, resultEntry, resultName, reason);
    if (!ok && reason == "OK")
        reason = "FAILED";

    if (ok && (action == "TAME_ID" || action == "TAME_FAMILY"))
    {
        PlayerbotFactory factory(bot, bot->GetLevel());
        factory.InitPet();
        factory.InitPetTalents();
    }

    if (ok && action != "DISMISS")
        RestoreHunterPetAutoCallStrategy(bot, botAI);

    SendHunterPetManageAck(requester, replyType, token, botName, action, resultEntry, resultName, reason);
}
// MB_HUNTER_PET_MANAGE_V1_END

// MB_GROUP_ACTION_V1_BEGIN
bool IsAllowedGroupAction(std::string const& action)
{
    return action == "DRINK" ||
        action == "RELEASE" ||
        action == "REVIVE" ||
        action == "SUMMON";
}

std::string GetNativeGroupActionName(std::string const& action)
{
    if (action == "DRINK")
        return "drink";
    if (action == "RELEASE")
        return "release";
    if (action == "REVIVE")
        return "spirit healer";
    if (action == "SUMMON")
        return "summon";

    return "";
}

bool ApplyNativeGroupAction(
    Player* requester,
    Player* bot,
    std::string const& nativeActionName)
{
    if (!requester || !bot || !requester->GetSession() || !bot->GetSession() ||
        !requester->IsInWorld() || !bot->IsInWorld() || nativeActionName.empty())
    {
        return false;
    }

    PlayerbotAI* const botAI = GetBotAI(bot);
    if (!botAI || !botAI->GetSecurity() ||
        !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
    {
        return false;
    }

    if (nativeActionName == "drink")
    {
        return botAI->DoSpecificAction(
            nativeActionName,
            Event(nativeActionName, "", requester),
            true);
    }

    SetPlayerbotFeedbackRoute(botAI, requester, true);
    bool const executed = botAI->DoSpecificAction(
        nativeActionName,
        Event(nativeActionName, "", requester),
        true);
    SetPlayerbotFeedbackRoute(botAI, requester, false);
    return executed;
}

void SendGroupActionAck(
    Player* requester,
    ChatMsg replyType,
    std::string const& requestToken,
    std::string const& action,
    uint32 matched,
    uint32 succeeded,
    uint32 failed,
    std::string const& reason)
{
    std::ostringstream payload;
    payload << requestToken
        << kFieldSeparator << action
        << kFieldSeparator << matched
        << kFieldSeparator << succeeded
        << kFieldSeparator << failed
        << kFieldSeparator << reason;

    SendAddonPacket(requester, replyType, "GROUP_ACTION_ACK", payload.str());
}

void RunGroupActionCommand(
    Player* requester,
    ChatMsg replyType,
    std::string const& requestToken,
    std::string const& actionValue)
{
    std::string const token = Trim(requestToken);
    std::string const action = ToUpper(Trim(actionValue));

    if (!requester || !IsValidRequestToken(token))
    {
        SendGroupActionAck(
            requester, replyType, token, action, 0, 0, 0, "BAD_TOKEN");
        return;
    }

    if (actionValue != action || !IsAllowedGroupAction(action))
    {
        SendGroupActionAck(
            requester, replyType, token, action, 0, 0, 0, "BAD_ACTION");
        return;
    }

    if (!ConsumeGroupOrderRateLimit(requester))
    {
        SendGroupActionAck(
            requester, replyType, token, action, 0, 0, 0, "RATE_LIMIT");
        return;
    }

    if (!RegisterGroupOrderToken(requester, token))
    {
        SendGroupActionAck(
            requester, replyType, token, action, 0, 0, 0, "REPLAY");
        return;
    }

    Group* const requesterGroup = requester->GetGroup();
    if (!requesterGroup)
    {
        SendGroupActionAck(
            requester, replyType, token, action, 0, 0, 0, "NO_GROUP");
        return;
    }

    std::string const nativeActionName = GetNativeGroupActionName(action);
    if (nativeActionName.empty())
    {
        SendGroupActionAck(
            requester, replyType, token, action, 0, 0, 0, "BAD_ACTION");
        return;
    }

    uint32 matched = 0;
    uint32 succeeded = 0;
    uint32 failed = 0;
    bool botLimitExceeded = false;

    for (Player* const bot : GetBridgeVisibleBots(requester))
    {
        if (!bot || bot->GetGroup() != requesterGroup)
            continue;

        if (matched >= kGroupOrderMaxMatchedBots)
        {
            botLimitExceeded = true;
            break;
        }

        ++matched;
        if (ApplyNativeGroupAction(requester, bot, nativeActionName))
            ++succeeded;
        else
            ++failed;
    }

    std::string reason = "OK";
    if (botLimitExceeded)
        reason = "BOT_LIMIT";
    else if (matched == 0)
        reason = "NO_BOTS";
    else if (failed > 0 && succeeded > 0)
        reason = "PARTIAL";
    else if (failed > 0)
        reason = "FAILED";

    SendGroupActionAck(
        requester,
        replyType,
        token,
        action,
        matched,
        succeeded,
        failed,
        reason);
}
// MB_GROUP_ACTION_V1_END
// MB_BOT_SUMMON_V1_BEGIN
void SendBotSummonAck(
    Player* requester,
    ChatMsg replyType,
    std::string const& token,
    std::string const& botName,
    bool ok,
    std::string const& reason)
{
    if (!requester)
        return;

    std::ostringstream payload;
    payload << token
        << kFieldSeparator << UrlEncodeField(botName)
        << kFieldSeparator << (ok ? "OK" : "ERR")
        << kFieldSeparator << UrlEncodeField(reason);
    SendAddonPacket(requester, replyType, "BOT_SUMMON_ACK", payload.str());
}

void RunBotSummonCommand(
    Player* requester,
    ChatMsg replyType,
    std::string const& botNameValue,
    std::string const& requestToken)
{
    std::string const botName = Trim(botNameValue);
    std::string const token = Trim(requestToken);
    Player* const bot = requester ? FindBotByName(requester, botName) : nullptr;
    std::string const effectiveBotName = bot ? bot->GetName() : botName;
    PlayerbotAI* const botAI = bot ? GetBotAI(bot) : nullptr;
    bool ok = false;
    std::string reason = "BAD_REQUEST";

    if (!requester || !requester->GetSession() || !requester->IsInWorld())
        reason = "NO_SESSION";
    else if (!ConsumeGroupOrderRateLimit(requester))
        reason = "RATE_LIMIT";
    else if (!RegisterGroupOrderToken(requester, token))
        reason = "REPLAY";
    else if (!bot)
        reason = "NO_BOT";
    else if (bot == requester)
        reason = "SELF_NOT_ALLOWED";
    else if (!bot->GetSession() || !bot->IsInWorld())
        reason = "BOT_UNAVAILABLE";
    else if (!botAI)
        reason = "NO_AI";
    else if (!IsBotMasteredByRequester(requester, bot))
        reason = "NOT_MASTER";
    else if (!botAI->GetSecurity() ||
             !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
        reason = "FORBIDDEN";
    else
    {
        ok = ApplyNativeGroupAction(requester, bot, "summon");
        reason = ok ? "OK" : "FAILED";
    }

    SendBotSummonAck(requester, replyType, token, effectiveBotName, ok, reason);
}
// MB_BOT_SUMMON_V1_END
// MB_BOT_RELEASE_V1_BEGIN
void SendBotReleaseAck(Player* requester, ChatMsg replyType, std::string const& token, std::string const& botName, bool ok, std::string const& reason)
{
    if (!requester) return;
    std::ostringstream payload;
    payload << token << kFieldSeparator << UrlEncodeField(botName) << kFieldSeparator << (ok ? "OK" : "ERR") << kFieldSeparator << UrlEncodeField(reason);
    SendAddonPacket(requester, replyType, "BOT_RELEASE_ACK", payload.str());
}

void RunBotReleaseCommand(Player* requester, ChatMsg replyType, std::string const& botNameValue, std::string const& requestToken)
{
    std::string const botName = Trim(botNameValue);
    std::string const token = Trim(requestToken);
    Player* const bot = requester ? FindBotByName(requester, botName) : nullptr;
    std::string const effectiveBotName = bot ? bot->GetName() : botName;
    PlayerbotAI* const botAI = bot ? GetBotAI(bot) : nullptr;
    bool ok = false;
    std::string reason = "BAD_REQUEST";
    if (!requester || !requester->GetSession() || !requester->IsInWorld()) reason = "NO_SESSION";
    else if (!ConsumeGroupOrderRateLimit(requester)) reason = "RATE_LIMIT";
    else if (!RegisterGroupOrderToken(requester, token)) reason = "REPLAY";
    else if (!bot) reason = "NO_BOT";
    else if (bot == requester) reason = "SELF_NOT_ALLOWED";
    else if (!bot->GetSession() || !bot->IsInWorld()) reason = "BOT_UNAVAILABLE";
    else if (!botAI) reason = "NO_AI";
    else if (!IsBotMasteredByRequester(requester, bot)) reason = "NOT_MASTER";
    else if (!botAI->GetSecurity() || !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester)) reason = "FORBIDDEN";
    else if (bot->IsAlive()) reason = "BOT_ALIVE";
    else { ok = ApplyNativeGroupAction(requester, bot, "release"); reason = ok ? "OK" : "FAILED"; }
    SendBotReleaseAck(requester, replyType, token, effectiveBotName, ok, reason);
}

void NotifyBotDeath(Player* bot)
{
    if (!bot || bot->IsAlive() || !bot->IsInWorld() || bot->IsBeingTeleported())
        return;

    PlayerbotAI* const botAI = GetBotAI(bot);
    Player* const masterCandidate = botAI ? botAI->GetMaster() : nullptr;
    if (!masterCandidate || masterCandidate == bot)
        return;

    // OnPlayerJustDied executes on the bot's map. The master's pointer may
    // belong to another map thread: compare addresses, never dereference it.
    Map const* const map = bot->GetMap();
    if (!map)
        return;

    Player* master = nullptr;
    for (auto const& reference : map->GetPlayers())
    {
        Player* const candidate = reference.GetSource();
        if (candidate == masterCandidate)
        {
            master = candidate;
            break;
        }
    }

    // Send only while the master is proven map-local. Cross-map notifications
    // require a separate, validated deferred-delivery design (not part of G0).
    if (!master || !master->GetSession() || !master->IsInWorld() ||
        master->IsBeingTeleported() || !IsBotMasteredByRequester(master, bot))
        return;

    SendAddonPacket(master, CHAT_MSG_WHISPER, "BOT_DEATH", UrlEncodeField(bot->GetName()));
}
// MB_BOT_RELEASE_V1_END
// MB_QUEST_ACCEPT_ALL_V1_BEGIN
std::set<uint32> CaptureQuestLogIds(Player* bot)
{
    std::set<uint32> questIds;
    if (!bot)
        return questIds;

    for (uint16 slot = 0; slot < MAX_QUEST_LOG_SIZE; ++slot)
    {
        uint32 const questId = bot->GetQuestSlotQuestId(slot);
        if (questId)
            questIds.insert(questId);
    }

    return questIds;
}

bool ApplyNativeQuestAcceptAll(
    Player* requester,
    Player* bot,
    uint32& accepted)
{
    accepted = 0;

    if (!requester || !bot || !requester->GetSession() || !bot->GetSession() ||
        !requester->IsInWorld() || !bot->IsInWorld())
    {
        return false;
    }

    PlayerbotAI* const botAI = GetBotAI(bot);
    if (!botAI || !botAI->GetSecurity() ||
        !botAI->GetSecurity()->CheckLevelFor(
            PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
    {
        return false;
    }

    std::set<uint32> const beforeQuestIds = CaptureQuestLogIds(bot);

    // The audited Playerbots "accept *" path is AcceptQuestAction with
    // Event("accept", "*", requester). Its bool return is false on the
    // wildcard path even when quests were accepted, so result measurement
    // must use the quest-log delta instead of DoSpecificAction's return value.
    std::string const addonFeedbackRoute =
        PLAYERBOT_CONFIG(CommandPrefix, commandPrefix) + "#a ";
    std::string const normalFeedbackRoute =
        PLAYERBOT_CONFIG(CommandPrefix, commandPrefix) + "#w ";

    botAI->HandleCommand(
        CHAT_MSG_PARTY, addonFeedbackRoute, requester);

    botAI->DoSpecificAction(
        "accept quest",
        Event("accept", "*", requester),
        true);

    botAI->HandleCommand(
        CHAT_MSG_PARTY, normalFeedbackRoute, requester);

    std::set<uint32> const afterQuestIds = CaptureQuestLogIds(bot);
    for (uint32 const questId : afterQuestIds)
    {
        if (beforeQuestIds.find(questId) == beforeQuestIds.end())
            ++accepted;
    }

    return true;
}

void SendQuestAcceptAllAck(
    Player* requester,
    ChatMsg replyType,
    std::string const& requestToken,
    uint32 matched,
    uint32 processed,
    uint32 accepted,
    std::string const& reason)
{
    std::ostringstream payload;
    payload << requestToken
        << kFieldSeparator << matched
        << kFieldSeparator << processed
        << kFieldSeparator << accepted
        << kFieldSeparator << reason;

    SendAddonPacket(
        requester, replyType, "QUEST_ACCEPT_ALL_ACK", payload.str());
}

void RunQuestAcceptAllCommand(
    Player* requester,
    ChatMsg replyType,
    std::string const& requestToken)
{
    std::string const token = Trim(requestToken);

    if (!requester || !IsValidRequestToken(token))
    {
        SendQuestAcceptAllAck(
            requester, replyType, token, 0, 0, 0, "BAD_TOKEN");
        return;
    }

    if (!ConsumeGroupOrderRateLimit(requester))
    {
        SendQuestAcceptAllAck(
            requester, replyType, token, 0, 0, 0, "RATE_LIMIT");
        return;
    }

    if (!RegisterGroupOrderToken(requester, token))
    {
        SendQuestAcceptAllAck(
            requester, replyType, token, 0, 0, 0, "REPLAY");
        return;
    }

    Group* const requesterGroup = requester->GetGroup();
    if (!requesterGroup)
    {
        SendQuestAcceptAllAck(
            requester, replyType, token, 0, 0, 0, "NO_GROUP");
        return;
    }

    uint32 matched = 0;
    uint32 processed = 0;
    uint32 accepted = 0;
    bool botLimitExceeded = false;

    for (Player* const bot : GetBridgeVisibleBots(requester))
    {
        if (!bot || bot->GetGroup() != requesterGroup)
            continue;

        if (matched >= kGroupOrderMaxMatchedBots)
        {
            botLimitExceeded = true;
            break;
        }

        ++matched;

        uint32 acceptedByBot = 0;
        if (ApplyNativeQuestAcceptAll(requester, bot, acceptedByBot))
        {
            ++processed;
            accepted += acceptedByBot;
        }
    }

    std::string reason = "OK";
    if (botLimitExceeded)
        reason = "BOT_LIMIT";
    else if (matched == 0)
        reason = "NO_BOTS";
    else if (processed == matched)
        reason = "OK";
    else if (processed > 0)
        reason = "PARTIAL";
    else
        reason = "FAILED";

    SendQuestAcceptAllAck(
        requester,
        replyType,
        token,
        matched,
        processed,
        accepted,
        reason);
}
// MB_QUEST_ACCEPT_ALL_V1_END
// MB_QUEST_TALK_V1_BEGIN

void SendQuestTalkAck(

    Player* requester,

    ChatMsg replyType,

    std::string const& requestToken,

    uint32 matched,

    uint32 processed,

    uint32 interacted,

    std::string const& reason)

{

    std::ostringstream payload;

    payload << requestToken

        << kFieldSeparator << matched

        << kFieldSeparator << processed

        << kFieldSeparator << interacted

        << kFieldSeparator << reason;



    SendAddonPacket(

        requester, replyType, "QUEST_TALK_ACK", payload.str());

}



bool ApplyNativeQuestTalk(Player* requester, Player* bot)

{

    if (!requester || !bot || !requester->GetSession() || !bot->GetSession() ||

        !requester->IsInWorld() || !bot->IsInWorld())

    {

        return false;

    }



    PlayerbotAI* const botAI = GetBotAI(bot);

    if (!botAI || !botAI->GetSecurity() ||

        !botAI->GetSecurity()->CheckLevelFor(

            PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))

    {

        return false;

    }



    // Playerbots-native feedback routing:

    // "#a " arms currentChat=CHAT_MSG_ADDON with an empty command, so

    // TellMaster/TellMasterNoFacing feedback is delivered as LANG_ADDON

    // instead of CHAT_MSG_WHISPER. "#w " restores the normal route after

    // both synchronous native actions complete.

    botAI->HandleCommand(CHAT_MSG_PARTY, "#a ", requester);



    bool const gossipInteracted = botAI->DoSpecificAction(

        "gossip hello",

        Event("talk", "", requester),

        true);



    bool const questInteracted = botAI->DoSpecificAction(

        "talk to quest giver",

        Event("talk", "", requester),

        true);



    botAI->HandleCommand(CHAT_MSG_PARTY, "#w ", requester);



    return gossipInteracted || questInteracted;

}



void RunQuestTalkCommand(

    Player* requester,

    ChatMsg replyType,

    std::string const& requestToken)

{

    std::string const token = Trim(requestToken);



    if (!requester || !requester->GetSession() || !requester->IsInWorld() ||

        !IsValidRequestToken(token))

    {

        SendQuestTalkAck(

            requester, replyType, token, 0, 0, 0, "BAD_TOKEN");

        return;

    }



    if (!ConsumeGroupOrderRateLimit(requester))

    {

        SendQuestTalkAck(

            requester, replyType, token, 0, 0, 0, "RATE_LIMIT");

        return;

    }



    if (!RegisterGroupOrderToken(requester, token))

    {

        SendQuestTalkAck(

            requester, replyType, token, 0, 0, 0, "REPLAY");

        return;

    }



    Group* const requesterGroup = requester->GetGroup();

    if (!requesterGroup)

    {

        SendQuestTalkAck(

            requester, replyType, token, 0, 0, 0, "NO_GROUP");

        return;

    }



    uint32 matched = 0;

    uint32 processed = 0;

    uint32 interacted = 0;

    bool botLimitExceeded = false;



    for (Player* const bot : GetBridgeVisibleBots(requester))

    {

        if (!bot || bot->GetGroup() != requesterGroup)

            continue;



        if (matched >= kGroupOrderMaxMatchedBots)

        {

            botLimitExceeded = true;

            break;

        }



        ++matched;

        ++processed;



        if (ApplyNativeQuestTalk(requester, bot))

            ++interacted;

    }



    std::string reason = "OK";

    if (botLimitExceeded)

        reason = "BOT_LIMIT";

    else if (matched == 0)

        reason = "NO_BOTS";

    else if (interacted == 0)

        reason = "FAILED";

    else if (interacted < processed)

        reason = "PARTIAL";



    SendQuestTalkAck(

        requester,

        replyType,

        token,

        matched,

        processed,

        interacted,

        reason);

}

// MB_QUEST_TALK_V1_END
// MB_QUEST_GAMEOBJECT_USE_V1_BEGIN
struct QuestGameObjectUseRateState
{
    std::deque<std::chrono::steady_clock::time_point> requests;
    std::deque<std::pair<std::string, std::chrono::steady_clock::time_point>> recentTokens;
};

std::map<uint32, QuestGameObjectUseRateState> sQuestGameObjectUseRateStates;

void PruneQuestGameObjectUseRateState(
    QuestGameObjectUseRateState& state,
    std::chrono::steady_clock::time_point const now)
{
    while (!state.requests.empty() &&
           now - state.requests.front() >= kGroupOrderRateWindow)
    {
        state.requests.pop_front();
    }

    while (!state.recentTokens.empty() &&
           now - state.recentTokens.front().second >= kGroupOrderReplayTtl)
    {
        state.recentTokens.pop_front();
    }

    while (state.recentTokens.size() > kGroupOrderMaxRecentTokens)
        state.recentTokens.pop_front();
}

bool ConsumeQuestGameObjectUseRateLimit(Player* requester)
{
    if (!requester)
        return false;

    std::chrono::steady_clock::time_point const now =
        std::chrono::steady_clock::now();
    uint32 const key = requester->GetGUID().GetCounter();
    QuestGameObjectUseRateState& state = sQuestGameObjectUseRateStates[key];

    PruneQuestGameObjectUseRateState(state, now);
    if (state.requests.size() >= kGroupOrderRateLimit)
        return false;

    state.requests.push_back(now);

    if (sQuestGameObjectUseRateStates.size() > kGroupOrderMaxRequesterStates)
    {
        for (auto it = sQuestGameObjectUseRateStates.begin();
             it != sQuestGameObjectUseRateStates.end();)
        {
            PruneQuestGameObjectUseRateState(it->second, now);

            if (it->first != key &&
                it->second.requests.empty() &&
                it->second.recentTokens.empty())
            {
                it = sQuestGameObjectUseRateStates.erase(it);
            }
            else
            {
                ++it;
            }
        }
    }

    return true;
}

bool RegisterQuestGameObjectUseToken(
    Player* requester,
    std::string const& token)
{
    if (!requester || !IsValidRequestToken(token))
        return false;

    std::chrono::steady_clock::time_point const now =
        std::chrono::steady_clock::now();
    uint32 const key = requester->GetGUID().GetCounter();
    QuestGameObjectUseRateState& state = sQuestGameObjectUseRateStates[key];

    PruneQuestGameObjectUseRateState(state, now);

    for (auto const& recent : state.recentTokens)
        if (recent.first == token)
            return false;

    state.recentTokens.push_back({token, now});
    while (state.recentTokens.size() > kGroupOrderMaxRecentTokens)
        state.recentTokens.pop_front();

    return true;
}

void SendQuestGameObjectUseAck(
    Player* requester,
    ChatMsg replyType,
    std::string const& requestToken,
    std::string const& botName,
    bool used,
    std::string const& reason)
{
    std::ostringstream payload;
    payload << requestToken
            << kFieldSeparator << UrlEncodeField(botName)
            << kFieldSeparator << (used ? 1 : 0)
            << kFieldSeparator << UrlEncodeField(reason);

    SendAddonPacket(
        requester,
        replyType,
        "QUEST_GAMEOBJECT_USE_ACK",
        payload.str());
}

bool ApplyNativeQuestGameObjectUse(
    Player* requester,
    Player* bot,
    std::string const& gameObjectName)
{
    if (!requester || !bot || gameObjectName.empty() ||
        !requester->GetSession() || !bot->GetSession() ||
        !requester->IsInWorld() || !bot->IsInWorld())
    {
        return false;
    }

    PlayerbotAI* const botAI = GetBotAI(bot);
    if (!botAI || !botAI->GetSecurity() ||
        !botAI->GetSecurity()->CheckLevelFor(
            PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
    {
        return false;
    }

    std::string const addonFeedbackRoute =
        PLAYERBOT_CONFIG(CommandPrefix, commandPrefix) + "#a ";
    std::string const normalFeedbackRoute =
        PLAYERBOT_CONFIG(CommandPrefix, commandPrefix) + "#w ";

    botAI->HandleCommand(
        CHAT_MSG_PARTY, addonFeedbackRoute, requester);

    bool const used = botAI->DoSpecificAction(
        "use",
        Event("use", gameObjectName, requester),
        true);

    botAI->HandleCommand(
        CHAT_MSG_PARTY, normalFeedbackRoute, requester);

    return used;
}

void RunQuestGameObjectUseCommand(
    Player* requester,
    ChatMsg replyType,
    std::string const& requestToken,
    std::string const& botNameValue,
    std::string const& gameObjectNameValue)
{
    std::string const token = Trim(requestToken);
    std::string const requestedBotName = Trim(botNameValue);
    std::string const gameObjectName = Trim(gameObjectNameValue);

    std::string effectiveBotName = requestedBotName;
    std::string reason = "OK";
    bool used = false;

    if (!requester || !requester->GetSession() ||
        !requester->IsInWorld() ||
        !IsValidRequestToken(token) ||
        requestedBotName.empty() ||
        gameObjectName.empty())
    {
        reason = "BAD_REQUEST";
    }
    else if (!ConsumeQuestGameObjectUseRateLimit(requester))
    {
        reason = "RATE_LIMIT";
    }
    else if (!RegisterQuestGameObjectUseToken(requester, token))
    {
        reason = "DUPLICATE";
    }
    else
    {
        Player* const bot = FindBotByName(requester, requestedBotName);
        if (!bot)
        {
            reason = "NO_BOT";
        }
        else
        {
            effectiveBotName = bot->GetName();

            PlayerbotAI* const botAI = GetBotAI(bot);
            if (!botAI || !botAI->GetSecurity() ||
                !botAI->GetSecurity()->CheckLevelFor(
                    PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
            {
                reason = "FORBIDDEN";
            }
            else if (!bot->GetSession() || !bot->IsInWorld())
            {
                reason = "NOT_READY";
            }
            else
            {
                used = ApplyNativeQuestGameObjectUse(
                    requester, bot, gameObjectName);

                if (!used)
                    reason = "FAILED";
            }
        }
    }

    SendQuestGameObjectUseAck(
        requester,
        replyType,
        token,
        effectiveBotName,
        used,
        reason);
}
// MB_QUEST_GAMEOBJECT_USE_V1_END
// MB_QUEST_REWARD_V1_BEGIN
struct QuestRewardRateState
{
    std::deque<std::chrono::steady_clock::time_point> requests;
    std::deque<std::pair<std::string, std::chrono::steady_clock::time_point>> recentTokens;
};

std::map<uint32, QuestRewardRateState> sQuestRewardRateStates;

void PruneQuestRewardRateState(
    QuestRewardRateState& state,
    std::chrono::steady_clock::time_point const now)
{
    while (!state.requests.empty() &&
           now - state.requests.front() >= kGroupOrderRateWindow)
    {
        state.requests.pop_front();
    }

    while (!state.recentTokens.empty() &&
           now - state.recentTokens.front().second >= kGroupOrderReplayTtl)
    {
        state.recentTokens.pop_front();
    }

    while (state.recentTokens.size() > kGroupOrderMaxRecentTokens)
        state.recentTokens.pop_front();
}

bool ConsumeQuestRewardRateLimit(Player* requester)
{
    if (!requester)
        return false;

    std::chrono::steady_clock::time_point const now =
        std::chrono::steady_clock::now();
    uint32 const key = requester->GetGUID().GetCounter();
    QuestRewardRateState& state = sQuestRewardRateStates[key];

    PruneQuestRewardRateState(state, now);
    if (state.requests.size() >= kGroupOrderRateLimit)
        return false;

    state.requests.push_back(now);

    if (sQuestRewardRateStates.size() > kGroupOrderMaxRequesterStates)
    {
        for (auto it = sQuestRewardRateStates.begin();
             it != sQuestRewardRateStates.end();)
        {
            PruneQuestRewardRateState(it->second, now);

            if (it->first != key &&
                it->second.requests.empty() &&
                it->second.recentTokens.empty())
            {
                it = sQuestRewardRateStates.erase(it);
            }
            else
            {
                ++it;
            }
        }
    }

    return true;
}

bool RegisterQuestRewardToken(
    Player* requester,
    std::string const& token)
{
    if (!requester || !IsValidRequestToken(token))
        return false;

    std::chrono::steady_clock::time_point const now =
        std::chrono::steady_clock::now();
    uint32 const key = requester->GetGUID().GetCounter();
    QuestRewardRateState& state = sQuestRewardRateStates[key];

    PruneQuestRewardRateState(state, now);

    for (auto const& recent : state.recentTokens)
        if (recent.first == token)
            return false;

    state.recentTokens.push_back({token, now});
    while (state.recentTokens.size() > kGroupOrderMaxRecentTokens)
        state.recentTokens.pop_front();

    return true;
}

void SendQuestRewardAck(
    Player* requester,
    ChatMsg replyType,
    std::string const& requestToken,
    std::string const& botName,
    bool rewarded,
    std::string const& reason)
{
    std::ostringstream payload;
    payload << requestToken
            << kFieldSeparator << UrlEncodeField(botName)
            << kFieldSeparator << (rewarded ? 1 : 0)
            << kFieldSeparator << UrlEncodeField(reason);

    SendAddonPacket(
        requester,
        replyType,
        "QUEST_REWARD_ACK",
        payload.str());
}

bool ApplyNativeQuestReward(
    Player* requester,
    Player* bot,
    std::string const& itemLink)
{
    if (!requester || !bot || itemLink.empty() ||
        !requester->GetSession() || !bot->GetSession() ||
        !requester->IsInWorld() || !bot->IsInWorld())
    {
        return false;
    }

    PlayerbotAI* const botAI = GetBotAI(bot);
    if (!botAI || !botAI->GetSecurity() ||
        !botAI->GetSecurity()->CheckLevelFor(
            PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
    {
        return false;
    }

    std::string const addonFeedbackRoute =
        PLAYERBOT_CONFIG(CommandPrefix, commandPrefix) + "#a ";
    std::string const normalFeedbackRoute =
        PLAYERBOT_CONFIG(CommandPrefix, commandPrefix) + "#w ";

    botAI->HandleCommand(
        CHAT_MSG_PARTY, addonFeedbackRoute, requester);

    bool const rewarded = botAI->DoSpecificAction(
        "reward",
        Event("reward", itemLink, requester),
        true);

    botAI->HandleCommand(
        CHAT_MSG_PARTY, normalFeedbackRoute, requester);

    return rewarded;
}

void RunQuestRewardCommand(
    Player* requester,
    ChatMsg replyType,
    std::string const& requestToken,
    std::string const& botNameValue,
    std::string const& itemLinkValue)
{
    std::string const token = Trim(requestToken);
    std::string const requestedBotName = Trim(botNameValue);
    std::string const itemLink = Trim(itemLinkValue);

    std::string effectiveBotName = requestedBotName;
    std::string reason = "OK";
    bool rewarded = false;

    if (!requester || !requester->GetSession() ||
        !requester->IsInWorld() ||
        !IsValidRequestToken(token) ||
        requestedBotName.empty() ||
        itemLink.empty())
    {
        reason = "BAD_REQUEST";
    }
    else if (!ConsumeQuestRewardRateLimit(requester))
    {
        reason = "RATE_LIMIT";
    }
    else if (!RegisterQuestRewardToken(requester, token))
    {
        reason = "DUPLICATE";
    }
    else
    {
        Player* const bot = FindBotByName(requester, requestedBotName);
        if (!bot)
        {
            reason = "NO_BOT";
        }
        else
        {
            effectiveBotName = bot->GetName();

            PlayerbotAI* const botAI = GetBotAI(bot);
            if (!botAI || !botAI->GetSecurity() ||
                !botAI->GetSecurity()->CheckLevelFor(
                    PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
            {
                reason = "FORBIDDEN";
            }
            else if (!bot->GetSession() || !bot->IsInWorld())
            {
                reason = "NOT_READY";
            }
            else
            {
                rewarded = ApplyNativeQuestReward(
                    requester, bot, itemLink);

                if (!rewarded)
                    reason = "FAILED";
            }
        }
    }

    SendQuestRewardAck(
        requester,
        replyType,
        token,
        effectiveBotName,
        rewarded,
        reason);
}
// MB_QUEST_REWARD_V1_END
// MB_RTSC_ORDER_V1_BEGIN
bool ParseRtscUnsigned(std::string const& value, uint32 maximum, uint32& parsed)
{
    if (value.empty())
        return false;

    uint32 current = 0;
    for (char const ch : value)
    {
        if (ch < '0' || ch > '9')
            return false;

        uint32 const digit = static_cast<uint32>(ch - '0');
        if (current > (maximum - digit) / 10)
            return false;

        current = current * 10 + digit;
        if (current > maximum)
            return false;
    }

    parsed = current;
    return true;
}

bool IsAllowedRtscOperation(std::string const& operation)
{
    return operation == "ENABLE" ||
        operation == "RESET" ||
        operation == "SELECT" ||
        operation == "CANCEL" ||
        operation == "SAVE" ||
        operation == "UNSAVE" ||
        operation == "GO";
}

bool IsAllowedRtscAudience(std::string const& audience)
{
    return audience == "ALL" ||
        audience == "TANK" ||
        audience == "HEALER" ||
        audience == "DPS" ||
        audience == "MELEE" ||
        audience == "RANGED" ||
        audience == "MELEE_DPS" ||
        audience == "RANGED_DPS" ||
        audience == "GROUPS";
}

std::string ValidateRtscShape(
    std::string const& operation,
    std::string const& audience,
    uint32 groupMask,
    uint32 slot)
{
    if (!IsAllowedRtscOperation(operation))
        return "BAD_OP";
    if (!IsAllowedRtscAudience(audience))
        return "BAD_AUDIENCE";

    bool const targeted = operation == "SELECT" || operation == "GO";
    if (targeted)
    {
        if (audience == "GROUPS")
        {
            if (groupMask < 1 || groupMask > 31)
                return "BAD_GROUP_MASK";
        }
        else if (groupMask != 0)
        {
            return "BAD_GROUP_MASK";
        }
    }
    else
    {
        if (audience != "ALL")
            return "BAD_COMBINATION";
        if (groupMask != 0)
            return "BAD_GROUP_MASK";
    }

    bool const slotRequired =
        operation == "SAVE" || operation == "UNSAVE" || operation == "GO";

    if (slotRequired)
    {
        if (slot < 1 || slot > 9)
            return "BAD_SLOT";
    }
    else if (slot != 0)
    {
        return "BAD_SLOT";
    }

    return "";
}

bool BotMatchesRtscAudience(
    PlayerbotAI* botAI,
    Player* bot,
    std::string const& audience,
    uint32 groupMask)
{
    if (!botAI || !bot)
        return false;

    if (audience == "ALL")
        return true;
    if (audience == "TANK")
        return botAI->IsTank(bot);
    if (audience == "HEALER")
        return botAI->IsHeal(bot);
    if (audience == "DPS")
        return !botAI->IsTank(bot) && !botAI->IsHeal(bot);
    if (audience == "RANGED")
        return botAI->IsRanged(bot);
    if (audience == "MELEE")
        return !botAI->IsRanged(bot);
    if (audience == "RANGED_DPS")
        return botAI->IsRanged(bot) && !botAI->IsTank(bot) && !botAI->IsHeal(bot);
    if (audience == "MELEE_DPS")
        return botAI->IsMelee(bot) && !botAI->IsTank(bot) && !botAI->IsHeal(bot);

    if (audience == "GROUPS")
    {
        uint32 const subgroupIndex = bot->GetSubGroup();
        if (subgroupIndex >= 5)
            return false;

        uint32 const subgroupBit = 1u << subgroupIndex;
        return (groupMask & subgroupBit) != 0;
    }

    return false;
}

std::string GetNativeRtscParam(std::string const& operation, uint32 slot)
{
    if (operation == "ENABLE")
        return "";
    if (operation == "RESET")
        return "reset";
    if (operation == "SELECT")
        return "select";
    if (operation == "CANCEL")
        return "cancel";
    if (operation == "SAVE")
        return "save " + std::to_string(slot);
    if (operation == "UNSAVE")
        return "unsave " + std::to_string(slot);
    if (operation == "GO")
        return "go " + std::to_string(slot);

    return "";
}

bool ApplyNativeRtscOrder(
    Player* requester,
    Player* bot,
    std::string const& operation,
    uint32 slot)
{
    if (!requester || !bot || !requester->GetSession() || !bot->GetSession() ||
        !requester->IsInWorld() || !bot->IsInWorld())
    {
        return false;
    }

    PlayerbotAI* const botAI = GetBotAI(bot);
    if (!botAI || !botAI->GetSecurity() ||
        !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
    {
        return false;
    }

    if (operation == "ENABLE")
    {
        uint32 constexpr rtscMoveSpell = 30758;
        if (requester->HasSpell(rtscMoveSpell))
            return true;

        SetPlayerbotFeedbackRoute(botAI, requester, true);
        botAI->DoSpecificAction(
            "rtsc",
            Event("rtsc", "", requester),
            true);
        SetPlayerbotFeedbackRoute(botAI, requester, false);

        return requester->HasSpell(rtscMoveSpell);
    }

    std::string const nativeParam = GetNativeRtscParam(operation, slot);
    if (operation == "RESET")
        SetPlayerbotFeedbackRoute(botAI, requester, true);

    bool const executed = botAI->DoSpecificAction(
        "rtsc",
        Event("rtsc", nativeParam, requester),
        true);

    if (operation == "RESET")
        SetPlayerbotFeedbackRoute(botAI, requester, false);

    if (executed)
        return true;

    if (operation == "SELECT")
    {
        AiObjectContext* const context = botAI->GetAiObjectContext();
        return context && context->GetValue<bool>("RTSC selected")->Get();
    }

    return false;
}

void SendRtscOrderAck(
    Player* requester,
    ChatMsg replyType,
    std::string const& requestToken,
    std::string const& operation,
    std::string const& audience,
    uint32 groupMask,
    uint32 slot,
    uint32 matched,
    uint32 succeeded,
    uint32 failed,
    std::string const& reason)
{
    std::ostringstream payload;
    payload << requestToken
        << kFieldSeparator << operation
        << kFieldSeparator << audience
        << kFieldSeparator << groupMask
        << kFieldSeparator << slot
        << kFieldSeparator << matched
        << kFieldSeparator << succeeded
        << kFieldSeparator << failed
        << kFieldSeparator << reason;

    SendAddonPacket(requester, replyType, "RTSC_ORDER_ACK", payload.str());
}

void RunRtscOrderCommand(
    Player* requester,
    ChatMsg replyType,
    std::string const& requestToken,
    std::string const& operationValue,
    std::string const& audienceValue,
    std::string const& groupMaskValue,
    std::string const& slotValue)
{
    std::string const token = Trim(requestToken);
    std::string const operation = ToUpper(Trim(operationValue));
    std::string const audience = ToUpper(Trim(audienceValue));

    uint32 groupMask = 0;
    uint32 slot = 0;

    if (!requester || !IsValidRequestToken(token))
    {
        SendRtscOrderAck(
            requester, replyType, token, operation, audience, groupMask, slot,
            0, 0, 0, "BAD_TOKEN");
        return;
    }

    if (operationValue != operation || !IsAllowedRtscOperation(operation))
    {
        SendRtscOrderAck(
            requester, replyType, token, operation, audience, groupMask, slot,
            0, 0, 0, "BAD_OP");
        return;
    }

    if (audienceValue != audience || !IsAllowedRtscAudience(audience))
    {
        SendRtscOrderAck(
            requester, replyType, token, operation, audience, groupMask, slot,
            0, 0, 0, "BAD_AUDIENCE");
        return;
    }

    if (!ParseRtscUnsigned(groupMaskValue, 31, groupMask))
    {
        SendRtscOrderAck(
            requester, replyType, token, operation, audience, 0, slot,
            0, 0, 0, "BAD_GROUP_MASK");
        return;
    }

    if (!ParseRtscUnsigned(slotValue, 9, slot))
    {
        SendRtscOrderAck(
            requester, replyType, token, operation, audience, groupMask, 0,
            0, 0, 0, "BAD_SLOT");
        return;
    }

    std::string const shapeReason =
        ValidateRtscShape(operation, audience, groupMask, slot);
    if (!shapeReason.empty())
    {
        SendRtscOrderAck(
            requester, replyType, token, operation, audience, groupMask, slot,
            0, 0, 0, shapeReason);
        return;
    }

    if (!ConsumeGroupOrderRateLimit(requester))
    {
        SendRtscOrderAck(
            requester, replyType, token, operation, audience, groupMask, slot,
            0, 0, 0, "RATE_LIMIT");
        return;
    }

    if (!RegisterGroupOrderToken(requester, token))
    {
        SendRtscOrderAck(
            requester, replyType, token, operation, audience, groupMask, slot,
            0, 0, 0, "REPLAY");
        return;
    }

    Group* const requesterGroup = requester->GetGroup();
    if (!requesterGroup)
    {
        SendRtscOrderAck(
            requester, replyType, token, operation, audience, groupMask, slot,
            0, 0, 0, "NO_GROUP");
        return;
    }

    uint32 matched = 0;
    uint32 succeeded = 0;
    uint32 failed = 0;
    bool botLimitExceeded = false;

    for (Player* const bot : GetBridgeVisibleBots(requester))
    {
        if (!bot || bot->GetGroup() != requesterGroup)
            continue;

        PlayerbotAI* const botAI = GetBotAI(bot);
        if (!BotMatchesRtscAudience(botAI, bot, audience, groupMask))
            continue;

        if (matched >= kGroupOrderMaxMatchedBots)
        {
            botLimitExceeded = true;
            break;
        }

        ++matched;
        if (ApplyNativeRtscOrder(requester, bot, operation, slot))
            ++succeeded;
        else
            ++failed;
    }

    std::string reason = "OK";
    if (botLimitExceeded)
        reason = "BOT_LIMIT";
    else if (matched == 0)
        reason = "NO_BOTS";
    else if (failed > 0 && succeeded > 0)
        reason = "PARTIAL";
    else if (failed > 0)
        reason = "FAILED";

    SendRtscOrderAck(
        requester,
        replyType,
        token,
        operation,
        audience,
        groupMask,
        slot,
        matched,
        succeeded,
        failed,
        reason);
}
// MB_RTSC_ORDER_V1_END
// MB_ATTACK_ORDER_V1_BEGIN
class BridgeAttackAction final : public AttackAction
{
public:
    explicit BridgeAttackAction(PlayerbotAI* botAI) : AttackAction(botAI, "bridge attack") {}

    Unit* GetTarget() override { return _requestedTarget; }

    bool AttackTarget(Unit* target)
    {
        return Attack(target);
    }

    void SetRequestedTarget(Unit* target) { _requestedTarget = target; }

private:
    Unit* _requestedTarget = nullptr;
};

bool IsBridgeRaidDpsHoldMultiplier(std::string const& name)
{
    // Only consult audited native raid hold rules (Playerbots #3040 and #3111).
    return name == "magtheridon hold dps" ||
           name == "hydross the unstable hold dps" ||
           name == "leotheras the blind hold dps" ||
           name == "fathom-lord karathress start hold dps" ||
           name == "fathom-lord karathress blessing hold dps" ||
           name == "kael'thas sunstrider hold dps" ||
           name == "kalecgos hold dps" ||
           name == "felmyst wait for landing dps" ||
           name == "eredar twins hold dps at start" ||
           name == "eredar twins control threat" ||
           name == "m'uru hold dps on entropius" ||
           name == "m'uru hold dps on m'uru" ||
           name == "kil'jaeden hold dps at start";
}

class ScopedBridgeRaidHoldTarget final
{
public:
    ScopedBridgeRaidHoldTarget(Value<Unit*>* value, Unit* requestedTarget)
        : _value(value), _previous(value ? value->Get() : nullptr)
    {
        // An unresolved current GUID also reads as null. Do not overwrite it.
        if (_previous && requestedTarget && _previous != requestedTarget)
        {
            _value->Set(requestedTarget);
            _changed = true;
        }
    }

    ~ScopedBridgeRaidHoldTarget()
    {
        if (_changed)
            _value->Set(_previous);
    }

    ScopedBridgeRaidHoldTarget(ScopedBridgeRaidHoldTarget const&) = delete;
    ScopedBridgeRaidHoldTarget& operator=(ScopedBridgeRaidHoldTarget const&) = delete;

private:
    Value<Unit*>* _value;
    Unit* _previous;
    bool _changed = false;
};

bool IsBridgeAttackHeldByRaid(PlayerbotAI* botAI, AiObjectContext* context, BridgeAttackAction& attack)
{
    Engine const* const engine = botAI->GetCurrentEngine();
    if (!engine)
        return false;

    for (Multiplier* const multiplier : engine->GetMultipliers())
    {
        if (!multiplier)
            continue;

        std::string const& name = multiplier->getName();
        if (!IsBridgeRaidDpsHoldMultiplier(name))
            continue;

        // These rules also inspect the current target. Evaluate a switch with
        // the intended target in both inputs, restoring the AI value on exit.
        bool const checkSwitch =
            name == "eredar twins control threat" || name == "kil'jaeden hold dps at start";
        ScopedBridgeRaidHoldTarget targetView(
            checkSwitch ? context->GetValue<Unit*>("current target") : nullptr, attack.GetTarget());
        if (multiplier->GetValue(&attack) <= 0.0f)
            return true;
    }

    return false;
}

enum class BridgeAttackOrderResult
{
    Applied,
    Failed,
    RaidDpsHold
};

bool IsAllowedAttackAudience(std::string const& audience)
{
    return audience == "ALL" ||
        audience == "TANK" ||
        audience == "HEALER" ||
        audience == "DPS" ||
        audience == "MELEE" ||
        audience == "RANGED";
}

bool BotMatchesAttackAudience(PlayerbotAI* botAI, Player* bot, std::string const& audience)
{
    if (!botAI || !bot)
        return false;

    if (audience == "ALL")
        return true;
    if (audience == "TANK")
        return botAI->IsTank(bot);
    if (audience == "HEALER")
        return botAI->IsHeal(bot);
    if (audience == "DPS")
        return !botAI->IsTank(bot) && !botAI->IsHeal(bot);
    if (audience == "RANGED")
        return botAI->IsRanged(bot);
    if (audience == "MELEE")
        return !botAI->IsRanged(bot);

    return false;
}

BridgeAttackOrderResult ApplyNativeAttackOrder(Player* requester, Player* bot, ObjectGuid const& targetGuid)
{
    if (!requester || !bot || !requester->GetSession() || !bot->GetSession() ||
        !requester->IsInWorld() || !bot->IsInWorld() || !targetGuid)
    {
        return BridgeAttackOrderResult::Failed;
    }

    PlayerbotAI* const botAI = GetBotAI(bot);
    if (!botAI || !botAI->GetSecurity() ||
        !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
    {
        return BridgeAttackOrderResult::Failed;
    }

    AiObjectContext* const context = botAI->GetAiObjectContext();
    if (!context)
        return BridgeAttackOrderResult::Failed;

    Unit* const target = botAI->GetUnit(targetGuid);
    if (!target || !target->IsInWorld())
        return BridgeAttackOrderResult::Failed;

    BridgeAttackAction attack(botAI);
    attack.SetRequestedTarget(target);
    if (IsBridgeAttackHeldByRaid(botAI, context, attack))
        return BridgeAttackOrderResult::RaidDpsHold;

    GuidVector const previousPrioritized = context->GetValue<GuidVector>("prioritized targets")->Get();
    GuidVector const requestedPrioritized = {targetGuid};
    context->GetValue<GuidVector>("prioritized targets")->Set(requestedPrioritized);

    if (!attack.AttackTarget(target))
    {
        context->GetValue<GuidVector>("prioritized targets")->Set(previousPrioritized);
        return BridgeAttackOrderResult::Failed;
    }

    context->GetValue<ObjectGuid>("pull target")->Set(targetGuid);

    bool const applied = bot->GetTarget() == targetGuid &&
        context->GetValue<Unit*>("current target")->Get() == target &&
        botAI->GetState() == BOT_STATE_COMBAT;
    return applied ? BridgeAttackOrderResult::Applied : BridgeAttackOrderResult::Failed;
}

void SendAttackOrderAck(
    Player* requester,
    ChatMsg replyType,
    std::string const& requestToken,
    std::string const& audience,
    uint32 matched,
    uint32 succeeded,
    uint32 failed,
    std::string const& reason)
{
    std::ostringstream payload;
    payload << requestToken
        << kFieldSeparator << audience
        << kFieldSeparator << matched
        << kFieldSeparator << succeeded
        << kFieldSeparator << failed
        << kFieldSeparator << reason;
    SendAddonPacket(requester, replyType, "ATTACK_ORDER_ACK", payload.str());
}

void RunAttackOrderCommand(
    Player* requester,
    ChatMsg replyType,
    std::string const& requestToken,
    std::string const& audienceValue)
{
    std::string const token = Trim(requestToken);
    std::string const audience = Trim(audienceValue);

    if (!requester || !IsValidRequestToken(token))
    {
        SendAttackOrderAck(requester, replyType, token, audience, 0, 0, 0, "BAD_TOKEN");
        return;
    }

    if (!IsAllowedAttackAudience(audience))
    {
        SendAttackOrderAck(requester, replyType, token, audience, 0, 0, 0, "BAD_AUDIENCE");
        return;
    }

    if (!ConsumeGroupOrderRateLimit(requester))
    {
        SendAttackOrderAck(requester, replyType, token, audience, 0, 0, 0, "RATE_LIMIT");
        return;
    }

    if (!RegisterGroupOrderToken(requester, token))
    {
        SendAttackOrderAck(requester, replyType, token, audience, 0, 0, 0, "REPLAY");
        return;
    }

    Group* const requesterGroup = requester->GetGroup();
    if (!requesterGroup)
    {
        SendAttackOrderAck(requester, replyType, token, audience, 0, 0, 0, "NO_GROUP");
        return;
    }

    ObjectGuid const targetGuid = requester->GetTarget();
    if (!targetGuid)
    {
        SendAttackOrderAck(requester, replyType, token, audience, 0, 0, 0, "NO_TARGET");
        return;
    }

    uint32 matched = 0;
    uint32 succeeded = 0;
    uint32 failed = 0;
    uint32 held = 0;
    bool botLimitExceeded = false;

    for (Player* const bot : GetBridgeVisibleBots(requester))
    {
        if (!bot || bot->GetGroup() != requesterGroup)
            continue;

        PlayerbotAI* const botAI = GetBotAI(bot);
        if (!BotMatchesAttackAudience(botAI, bot, audience))
            continue;

        if (matched >= kGroupOrderMaxMatchedBots)
        {
            botLimitExceeded = true;
            break;
        }

        ++matched;
        BridgeAttackOrderResult const result = ApplyNativeAttackOrder(requester, bot, targetGuid);
        if (result == BridgeAttackOrderResult::Applied)
            ++succeeded;
        else
        {
            ++failed;
            if (result == BridgeAttackOrderResult::RaidDpsHold)
                ++held;
        }
    }

    std::string reason = "OK";
    if (botLimitExceeded)
        reason = "BOT_LIMIT";
    else if (matched == 0)
        reason = "NO_BOTS";
    else if (failed > 0 && succeeded > 0)
        reason = "PARTIAL";
    else if (held == matched)
        reason = "RAID_DPS_HOLD";
    else if (failed > 0)
        reason = "FAILED";

    SendAttackOrderAck(requester, replyType, token, audience, matched, succeeded, failed, reason);
}
// MB_ATTACK_ORDER_V1_END

bool ConsumeStrategyMutationRateLimit(Player* requester)
{
    if (!requester)
        return false;

    std::chrono::steady_clock::time_point const now = std::chrono::steady_clock::now();
    std::string const key = requester->GetName();
    StrategyMutationRateState& state = sStrategyMutationRateStates[key];

    while (!state.requests.empty() && now - state.requests.front() >= kStrategyMutationRateWindow)
        state.requests.pop_front();

    if (state.requests.size() >= kStrategyMutationRateLimit)
        return false;

    state.requests.push_back(now);

    if (sStrategyMutationRateStates.size() > 512)
    {
        for (auto it = sStrategyMutationRateStates.begin(); it != sStrategyMutationRateStates.end();)
        {
            while (!it->second.requests.empty() && now - it->second.requests.front() >= kStrategyMutationRateWindow)
                it->second.requests.pop_front();

            if (it->second.requests.empty() && it->first != key)
                it = sStrategyMutationRateStates.erase(it);
            else
                ++it;
        }
    }

    return true;
}

bool ResolveRogueDpsStrategyAlias(
    Player* bot,
    BotState botState,
    std::string const& changes,
    std::vector<StrategyMutationOperation> const& operations,
    std::string& resolvedChanges,
    std::vector<StrategyMutationOperation>& resolvedOperations)
{
    resolvedChanges = changes;
    resolvedOperations = operations;

    if (!bot || botState != BOT_STATE_COMBAT || bot->getClass() != CLASS_ROGUE)
        return true;

    bool hasDpsAlias = false;
    for (StrategyMutationOperation const& operation : operations)
    {
        if (operation.name == "dps")
        {
            hasDpsAlias = true;
            break;
        }
    }

    if (!hasDpsAlias)
        return true;

    std::string strategyName;
    switch (AiFactory::GetPlayerSpecTab(bot))
    {
        case ROGUE_TAB_COMBAT:
            strategyName = "combat";
            break;
        case ROGUE_TAB_ASSASSINATION:
        case ROGUE_TAB_SUBTLETY:
            strategyName = "assassin";
            break;
        default:
            return false;
    }

    std::ostringstream normalized;
    bool first = true;
    for (StrategyMutationOperation& operation : resolvedOperations)
    {
        if (operation.name == "dps")
            operation.name = strategyName;

        if (!first)
            normalized << ',';

        normalized << (operation.enable ? '+' : '-') << operation.name;
        first = false;
    }

    resolvedChanges = normalized.str();
    return !resolvedChanges.empty() && resolvedChanges.size() <= kMaxCommandLength;
}

// Resolve Playerbots factory aliases to the canonical names stored by Engine::addStrategy.
// Keep unknown names unchanged to preserve existing native command behavior.
bool ResolveStrategyMutationCanonicalNames(
    PlayerbotAI* botAI,
    std::vector<StrategyMutationOperation>& operations,
    std::string& changes)
{
    if (!botAI || !botAI->GetAiObjectContext())
        return false;

    AiObjectContext* const context = botAI->GetAiObjectContext();
    std::ostringstream normalized;
    bool first = true;
    for (StrategyMutationOperation& operation : operations)
    {
        if (Strategy* const strategy = context->GetStrategy(operation.name))
        {
            std::string const canonicalName = strategy->getName();
            if (!IsValidStrategyName(canonicalName))
                return false;
            operation.name = canonicalName;
        }

        if (!first)
            normalized << ',';
        normalized << (operation.enable ? '+' : '-') << operation.name;
        first = false;
    }

    changes = normalized.str();
    return !changes.empty() && changes.size() <= kMaxCommandLength;
}

bool VerifyStrategyMutationResult(
    PlayerbotAI* botAI,
    BotState botState,
    std::vector<StrategyMutationOperation> const& operations)
{
    if (!botAI)
        return false;

    std::set<std::string> verifiedStrategies;
    for (auto operation = operations.rbegin(); operation != operations.rend(); ++operation)
    {
        if (!verifiedStrategies.insert(operation->name).second)
            continue;

        if (botAI->HasStrategy(operation->name, botState) != operation->enable)
            return false;
    }

    return true;
}

void CollectCarriedWarlockStoneEnchantIds(Item* item, std::set<uint32>& enchantIds)
{
    if (!item)
        return;

    ItemTemplate const* const proto = item->GetTemplate();
    if (!proto)
        return;

    std::string const itemName = ToLower(proto->Name1);
    if (itemName.find("firestone") == std::string::npos && itemName.find("spellstone") == std::string::npos)
        return;

    for (uint8 spellIndex = 0; spellIndex < MAX_ITEM_PROTO_SPELLS; ++spellIndex)
    {
        uint32 const spellId = proto->Spells[spellIndex].SpellId;
        if (!spellId)
            continue;

        SpellInfo const* const spellInfo = sSpellMgr->GetSpellInfo(spellId);
        if (!spellInfo)
            continue;

        for (uint8 effectIndex = 0; effectIndex < MAX_SPELL_EFFECTS; ++effectIndex)
        {
            SpellEffectInfo const& effect = spellInfo->Effects[effectIndex];
            if (effect.Effect == SPELL_EFFECT_ENCHANT_ITEM_TEMPORARY && effect.MiscValue > 0)
                enchantIds.insert(static_cast<uint32>(effect.MiscValue));
        }
    }
}


void CollectCarriedWarlockStoneEnchantIdsForKind(
    Item* item,
    std::string const& stoneName,
    std::set<uint32>& enchantIds)
{
    if (!item || stoneName.empty())
        return;

    ItemTemplate const* const proto = item->GetTemplate();
    if (!proto)
        return;

    std::string const itemName = ToLower(proto->Name1);
    if (itemName.find(stoneName) == std::string::npos)
        return;

    for (uint8 spellIndex = 0; spellIndex < MAX_ITEM_PROTO_SPELLS; ++spellIndex)
    {
        uint32 const spellId = proto->Spells[spellIndex].SpellId;
        if (!spellId)
            continue;

        SpellInfo const* const spellInfo = sSpellMgr->GetSpellInfo(spellId);
        if (!spellInfo)
            continue;

        for (uint8 effectIndex = 0; effectIndex < MAX_SPELL_EFFECTS; ++effectIndex)
        {
            SpellEffectInfo const& effect = spellInfo->Effects[effectIndex];
            if (effect.Effect == SPELL_EFFECT_ENCHANT_ITEM_TEMPORARY && effect.MiscValue > 0)
                enchantIds.insert(static_cast<uint32>(effect.MiscValue));
        }
    }
}

std::set<uint32> GetCarriedWarlockStoneEnchantIdsForKind(Player* bot, std::string const& stoneName)
{
    std::set<uint32> enchantIds;
    if (!bot || stoneName.empty())
        return enchantIds;

    for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
        CollectCarriedWarlockStoneEnchantIdsForKind(
            bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot), stoneName, enchantIds);

    for (uint8 bag = INVENTORY_SLOT_BAG_START; bag < INVENTORY_SLOT_BAG_END; ++bag)
    {
        Bag* const pBag = static_cast<Bag*>(bot->GetItemByPos(INVENTORY_SLOT_BAG_0, bag));
        if (!pBag)
            continue;

        for (uint8 slot = 0; slot < pBag->GetBagSize(); ++slot)
            CollectCarriedWarlockStoneEnchantIdsForKind(pBag->GetItemByPos(slot), stoneName, enchantIds);
    }

    return enchantIds;
}

struct WarlockStoneEnchantCatalog
{
    std::set<uint32> firestoneEnchantIds;
    std::set<uint32> spellstoneEnchantIds;
};

void CollectWarlockStoneEnchantIdsFromTemplate(
    ItemTemplate const& proto,
    std::set<uint32>& enchantIds)
{
    for (uint8 spellIndex = 0; spellIndex < MAX_ITEM_PROTO_SPELLS; ++spellIndex)
    {
        uint32 const spellId = proto.Spells[spellIndex].SpellId;
        if (!spellId)
            continue;

        SpellInfo const* const spellInfo = sSpellMgr->GetSpellInfo(spellId);
        if (!spellInfo)
            continue;

        for (uint8 effectIndex = 0; effectIndex < MAX_SPELL_EFFECTS; ++effectIndex)
        {
            SpellEffectInfo const& effect = spellInfo->Effects[effectIndex];
            if (effect.Effect == SPELL_EFFECT_ENCHANT_ITEM_TEMPORARY && effect.MiscValue > 0)
                enchantIds.insert(static_cast<uint32>(effect.MiscValue));
        }
    }
}

WarlockStoneEnchantCatalog BuildWarlockStoneEnchantCatalog()
{
    WarlockStoneEnchantCatalog catalog;

    ItemTemplateContainer const* const itemTemplates = sObjectMgr->GetItemTemplateStore();
    if (!itemTemplates)
        return catalog;

    for (ItemTemplateContainer::value_type const& itemTemplatePair : *itemTemplates)
    {
        ItemTemplate const& proto = itemTemplatePair.second;
        std::string const itemName = ToLower(proto.Name1);

        bool const isFirestone = itemName.find("firestone") != std::string::npos;
        bool const isSpellstone = itemName.find("spellstone") != std::string::npos;
        if (isFirestone == isSpellstone)
            continue;

        CollectWarlockStoneEnchantIdsFromTemplate(
            proto,
            isFirestone ? catalog.firestoneEnchantIds : catalog.spellstoneEnchantIds);
    }

    return catalog;
}

WarlockStoneEnchantCatalog const& GetWarlockStoneEnchantCatalog()
{
    static WarlockStoneEnchantCatalog const catalog = BuildWarlockStoneEnchantCatalog();
    return catalog;
}

bool IsKnownWarlockStoneEnchant(uint32 enchantId)
{
    if (!enchantId)
        return false;

    WarlockStoneEnchantCatalog const& catalog = GetWarlockStoneEnchantCatalog();
    return catalog.firestoneEnchantIds.find(enchantId) != catalog.firestoneEnchantIds.end() ||
        catalog.spellstoneEnchantIds.find(enchantId) != catalog.spellstoneEnchantIds.end();
}

std::string ClassifyWarlockStoneEnchant(uint32 enchantId)
{
    if (!enchantId)
        return "NONE";

    WarlockStoneEnchantCatalog const& catalog = GetWarlockStoneEnchantCatalog();
    bool const isFirestone = catalog.firestoneEnchantIds.find(enchantId) != catalog.firestoneEnchantIds.end();
    bool const isSpellstone = catalog.spellstoneEnchantIds.find(enchantId) != catalog.spellstoneEnchantIds.end();

    if (isFirestone != isSpellstone)
        return isFirestone ? "FIRESTONE" : "SPELLSTONE";

    return "OTHER";
}

bool IsWarlockStoneEnchantForKind(uint32 enchantId, std::string const& stoneName)
{
    std::string const kind = ClassifyWarlockStoneEnchant(enchantId);
    return (stoneName == "firestone" && kind == "FIRESTONE") ||
        (stoneName == "spellstone" && kind == "SPELLSTONE");
}

enum class WarlockStoneSwitchResult
{
    NotRequired,
    Applied,
    Failed
};

bool IsWarlockStoneStrategyMutation(
    Player* bot,
    BotState botState,
    std::vector<StrategyMutationOperation> const& operations)
{
    if (!bot || botState != BOT_STATE_NON_COMBAT || bot->getClass() != CLASS_WARLOCK)
        return false;

    for (StrategyMutationOperation const& operation : operations)
    {
        if (operation.name == "firestone" || operation.name == "spellstone")
            return true;
    }

    return false;
}

std::map<std::string, bool> CaptureStrategyMutationState(
    PlayerbotAI* botAI,
    BotState botState,
    std::vector<StrategyMutationOperation> const& operations)
{
    std::map<std::string, bool> states;
    if (!botAI)
        return states;

    for (StrategyMutationOperation const& operation : operations)
    {
        if (states.find(operation.name) == states.end())
            states.emplace(operation.name, botAI->HasStrategy(operation.name, botState));
    }

    return states;
}

bool RollbackNativeStrategyMutation(
    Player* requester,
    PlayerbotAI* botAI,
    std::string const& actionName,
    BotState botState,
    std::map<std::string, bool> const& priorStates)
{
    if (!requester || !botAI)
        return false;

    if (priorStates.empty())
        return true;

    std::ostringstream changes;
    std::vector<StrategyMutationOperation> rollbackOperations;
    bool first = true;

    for (auto const& priorState : priorStates)
    {
        if (!first)
            changes << ',';

        changes << (priorState.second ? '+' : '-') << priorState.first;
        rollbackOperations.push_back({priorState.second, priorState.first});
        first = false;
    }

    if (!botAI->DoSpecificAction(actionName, Event(actionName, changes.str(), requester), true))
        return false;

    return VerifyStrategyMutationResult(botAI, botState, rollbackOperations);
}

// MB_WARLOCK_STONE_FINAL_V1_BEGIN
bool ResolveWarlockStoneDestination(
    bool hadFirestoneStrategy,
    bool hadSpellstoneStrategy,
    bool hasFirestoneStrategy,
    bool hasSpellstoneStrategy,
    std::string& desiredStone)
{
    desiredStone.clear();

    if (hasFirestoneStrategy && !hasSpellstoneStrategy &&
        (!hadFirestoneStrategy || hadSpellstoneStrategy))
    {
        desiredStone = "firestone";
    }
    else if (!hasFirestoneStrategy && hasSpellstoneStrategy &&
        (hadFirestoneStrategy || !hadSpellstoneStrategy))
    {
        desiredStone = "spellstone";
    }
    else if (!hasFirestoneStrategy && !hasSpellstoneStrategy &&
        (hadFirestoneStrategy || hadSpellstoneStrategy))
    {
        desiredStone = "none";
    }

    return !desiredStone.empty();
}

bool UseWarlockStoneItemSilently(
    Player* bot,
    PlayerbotAI* botAI,
    std::string const& stoneName,
    Item* expectedTarget)
{
    if (!bot || !bot->GetSession() || !botAI || !botAI->GetAiObjectContext() || !expectedTarget ||
        (stoneName != "firestone" && stoneName != "spellstone"))
    {
        return false;
    }

    std::vector<Item*> const items =
        botAI->GetAiObjectContext()->GetValue<std::vector<Item*>>("inventory items", stoneName)->Get();
    if (items.empty())
        return false;

    Item* const stoneItem = *items.begin();
    ItemTemplate const* const stoneTemplate = stoneItem ? stoneItem->GetTemplate() : nullptr;
    if (!stoneItem || !stoneTemplate || bot->CanUseItem(stoneItem) != EQUIP_ERR_OK ||
        bot->IsNonMeleeSpellCast(false))
    {
        return false;
    }

    uint32 spellId = 0;
    for (uint8 i = 0; i < MAX_ITEM_PROTO_SPELLS; ++i)
    {
        if (stoneTemplate->Spells[i].SpellId <= 0)
            continue;

        spellId = stoneTemplate->Spells[i].SpellId;
        if (!botAI->CanCastSpell(spellId, bot, false, nullptr, stoneItem))
            return false;
    }

    if (!spellId)
        return false;

    SpellInfo const* const spellInfo = sSpellMgr->GetSpellInfo(spellId);
    if (!spellInfo || !(spellInfo->Targets & TARGET_FLAG_ITEM))
        return false;

    Item* const itemForSpell =
        botAI->GetAiObjectContext()->GetValue<Item*>("item for spell", spellId)->Get();
    if (!itemForSpell || itemForSpell != expectedTarget ||
        itemForSpell->GetEnchantmentId(TEMP_ENCHANTMENT_SLOT))
    {
        return false;
    }

    bot->ClearUnitState(UNIT_STATE_CHASE);
    bot->ClearUnitState(UNIT_STATE_FOLLOW);

    if (bot->isMoving())
    {
        bot->StopMoving();
        botAI->SetNextCheckDelay(PLAYERBOT_CONFIG(GlobalCoolDown, globalCoolDown));
        return false;
    }

    uint8 const bagIndex = stoneItem->GetBagSlot();
    uint8 const slot = stoneItem->GetSlot();
    ObjectGuid const itemGuid = stoneItem->GetGUID();
    uint32 const targetFlag = TARGET_FLAG_ITEM;

    WorldPacket packet(CMSG_USE_ITEM);
    packet << bagIndex << slot << uint8(1) << spellId << itemGuid << uint32(0) << uint8(0);
    packet << targetFlag;
    packet << itemForSpell->GetGUID().WriteAsPacked();

    uint32 const castTime = spellInfo->CalcCastTime();
    botAI->SetNextCheckDelay(castTime + PLAYERBOT_CONFIG(ReactDelay, reactDelay));
    bot->GetSession()->HandleUseItemOpcode(packet);
    return true;
}
// MB_WARLOCK_STONE_FINAL_V1_END

WarlockStoneSwitchResult TryForceWarlockStoneSwitch(
    Player* requester,
    Player* bot,
    PlayerbotAI* botAI,
    BotState botState,
    bool hadFirestoneStrategy,
    bool hadSpellstoneStrategy)
{
    if (!requester || !bot || !botAI || botState != BOT_STATE_NON_COMBAT || bot->getClass() != CLASS_WARLOCK)
        return WarlockStoneSwitchResult::NotRequired;

    bool const hasFirestoneStrategy = botAI->HasStrategy("firestone", BOT_STATE_NON_COMBAT);
    bool const hasSpellstoneStrategy = botAI->HasStrategy("spellstone", BOT_STATE_NON_COMBAT);

    std::string desiredStone;
    if (!ResolveWarlockStoneDestination(
            hadFirestoneStrategy,
            hadSpellstoneStrategy,
            hasFirestoneStrategy,
            hasSpellstoneStrategy,
            desiredStone))
    {
        return WarlockStoneSwitchResult::NotRequired;
    }

    Item* const mainHand = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND);
    if (!mainHand)
        return WarlockStoneSwitchResult::NotRequired;

    uint32 const currentEnchantId = mainHand->GetEnchantmentId(TEMP_ENCHANTMENT_SLOT);

    if (desiredStone == "none")
    {
        if (!currentEnchantId)
            return WarlockStoneSwitchResult::NotRequired;

        if (!IsKnownWarlockStoneEnchant(currentEnchantId))
        {
            if (BridgeConsoleLogsEnabled())
            {
                LOG_INFO(
                    "playerbots",
                    "MultiBotBridge warlock stone disable preserved foreign temp enchant bot={} currentEnchant={}",
                    bot->GetName(),
                    currentEnchantId);
            }
            return WarlockStoneSwitchResult::NotRequired;
        }

        if (bot->IsInCombat())
            return WarlockStoneSwitchResult::Failed;

        bot->ApplyEnchantment(mainHand, TEMP_ENCHANTMENT_SLOT, false);
        mainHand->ClearEnchantment(TEMP_ENCHANTMENT_SLOT);

        bool const cleared = mainHand->GetEnchantmentId(TEMP_ENCHANTMENT_SLOT) == 0;
        if (!cleared)
            bot->ApplyEnchantment(mainHand, TEMP_ENCHANTMENT_SLOT, true);

        if (BridgeConsoleLogsEnabled())
        {
            LOG_INFO(
                "playerbots",
                "MultiBotBridge warlock stone disabled bot={} previousEnchant={} cleared={}",
                bot->GetName(),
                currentEnchantId,
                cleared);
        }

        return cleared ? WarlockStoneSwitchResult::Applied : WarlockStoneSwitchResult::Failed;
    }

    if (currentEnchantId && !IsKnownWarlockStoneEnchant(currentEnchantId))
    {
        if (BridgeConsoleLogsEnabled())
        {
            LOG_INFO(
                "playerbots",
                "MultiBotBridge warlock stone switch skipped bot={} requested={} currentEnchant={} reason=UNRECOGNIZED_TEMP_ENCHANT",
                bot->GetName(),
                desiredStone,
                currentEnchantId);
        }
        return WarlockStoneSwitchResult::NotRequired;
    }

    if (currentEnchantId)
    {
        std::string const currentKind = ClassifyWarlockStoneEnchant(currentEnchantId);
        if ((desiredStone == "firestone" && currentKind == "FIRESTONE") ||
            (desiredStone == "spellstone" && currentKind == "SPELLSTONE"))
        {
            return WarlockStoneSwitchResult::NotRequired;
        }
    }

    uint32 const currentEnchantDuration =
        currentEnchantId ? mainHand->GetEnchantmentDuration(TEMP_ENCHANTMENT_SLOT) : 0;
    uint32 const currentEnchantCharges =
        currentEnchantId ? mainHand->GetEnchantmentCharges(TEMP_ENCHANTMENT_SLOT) : 0;

    // stateScope N selects the non-combat strategy bucket; it is not a runtime combat-state guarantee.
    // Re-check immediately before touching or applying the equipped enchantment.
    if (bot->IsInCombat())
    {
        if (BridgeConsoleLogsEnabled())
        {
            LOG_INFO(
                "playerbots",
                "MultiBotBridge warlock stone switch skipped bot={} requested={} currentEnchant={} reason=RUNTIME_COMBAT_BEFORE_ENCHANT_CHANGE",
                bot->GetName(),
                desiredStone,
                currentEnchantId);
        }
        return WarlockStoneSwitchResult::Failed;
    }

    if (currentEnchantId)
    {
        bot->ApplyEnchantment(mainHand, TEMP_ENCHANTMENT_SLOT, false);
        mainHand->ClearEnchantment(TEMP_ENCHANTMENT_SLOT);
    }

    bool const applied = UseWarlockStoneItemSilently(bot, botAI, desiredStone, mainHand);
    if (!applied)
    {
        if (currentEnchantId)
        {
            // Restore the exact persistent temporary-enchant fields and re-apply its equipped effects/duration tracking.
            mainHand->SetEnchantment(
                TEMP_ENCHANTMENT_SLOT,
                currentEnchantId,
                currentEnchantDuration,
                currentEnchantCharges,
                bot->GetGUID());
            bot->ApplyEnchantment(mainHand, TEMP_ENCHANTMENT_SLOT, true);
        }

        bool const restored = !currentEnchantId ||
            (mainHand->GetEnchantmentId(TEMP_ENCHANTMENT_SLOT) == currentEnchantId &&
             mainHand->GetEnchantmentDuration(TEMP_ENCHANTMENT_SLOT) == currentEnchantDuration &&
             mainHand->GetEnchantmentCharges(TEMP_ENCHANTMENT_SLOT) == currentEnchantCharges);

        if (BridgeConsoleLogsEnabled())
        {
            LOG_INFO(
                "playerbots",
                "MultiBotBridge warlock stone silent use failed bot={} requested={} previousEnchant={} previousDuration={} previousCharges={} enchantRestored={}",
                bot->GetName(),
                desiredStone,
                currentEnchantId,
                currentEnchantDuration,
                currentEnchantCharges,
                restored);
        }

        return WarlockStoneSwitchResult::Failed;
    }

    if (BridgeConsoleLogsEnabled())
    {
        LOG_INFO(
            "playerbots",
            "MultiBotBridge warlock stone silent use submitted bot={} requested={} previousEnchant={} resultingEnchant={}",
            bot->GetName(),
            desiredStone,
            currentEnchantId,
            mainHand->GetEnchantmentId(TEMP_ENCHANTMENT_SLOT));
    }

    return WarlockStoneSwitchResult::Applied;
}

bool ApplyNativeStrategyMutation(
    Player* requester,
    Player* bot,
    std::string const& actionName,
    BotState botState,
    std::string const& changes,
    std::vector<StrategyMutationOperation> const& operations)
{
    if (!requester || !bot)
        return false;

    PlayerbotAI* const botAI = GetBotAI(bot);
    if (!botAI || !botAI->GetSecurity() ||
        !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
    {
        return false;
    }

    std::string resolvedChanges;
    std::vector<StrategyMutationOperation> resolvedOperations;
    if (!ResolveRogueDpsStrategyAlias(
            bot, botState, changes, operations, resolvedChanges, resolvedOperations))
    {
        return false;
    }

    if (!ResolveStrategyMutationCanonicalNames(botAI, resolvedOperations, resolvedChanges))
        return false;

    bool const isWarlockStoneMutation = IsWarlockStoneStrategyMutation(bot, botState, resolvedOperations);
    if (isWarlockStoneMutation && bot->IsInCombat())
    {
        if (BridgeConsoleLogsEnabled())
        {
            LOG_INFO(
                "playerbots",
                "MultiBotBridge warlock stone strategy mutation rejected bot={} reason=RUNTIME_COMBAT_BEFORE_MUTATION",
                bot->GetName());
        }
        return false;
    }

    std::map<std::string, bool> priorStrategyStates;
    if (isWarlockStoneMutation)
        priorStrategyStates = CaptureStrategyMutationState(botAI, botState, resolvedOperations);

    bool const hadFirestoneStrategy =
        botState == BOT_STATE_NON_COMBAT && botAI->HasStrategy("firestone", BOT_STATE_NON_COMBAT);
    bool const hadSpellstoneStrategy =
        botState == BOT_STATE_NON_COMBAT && botAI->HasStrategy("spellstone", BOT_STATE_NON_COMBAT);

    if (!botAI->DoSpecificAction(actionName, Event(actionName, resolvedChanges, requester), true))
        return false;

    if (!VerifyStrategyMutationResult(botAI, botState, resolvedOperations))
        return false;

    WarlockStoneSwitchResult const stoneSwitchResult = TryForceWarlockStoneSwitch(
        requester,
        bot,
        botAI,
        botState,
        hadFirestoneStrategy,
        hadSpellstoneStrategy);

    if (stoneSwitchResult == WarlockStoneSwitchResult::Failed)
    {
        bool const strategyRollbackSucceeded = RollbackNativeStrategyMutation(
            requester,
            botAI,
            actionName,
            botState,
            priorStrategyStates);

        if (BridgeConsoleLogsEnabled())
        {
            LOG_INFO(
                "playerbots",
                "MultiBotBridge warlock stone strategy rollback bot={} succeeded={}",
                bot->GetName(),
                strategyRollbackSucceeded);
        }

        return false;
    }

    return true;
}
void SendStrategyMutationAck(
    Player* requester,
    ChatMsg replyType,
    std::string const& scope,
    std::string const& target,
    std::string const& token,
    std::string const& stateScope,
    uint32 matched,
    uint32 succeeded,
    uint32 failed,
    std::string const& reason)
{
    std::ostringstream payload;
    payload << scope
        << kFieldSeparator << UrlEncodeField(target)
        << kFieldSeparator << token
        << kFieldSeparator << stateScope
        << kFieldSeparator << matched
        << kFieldSeparator << succeeded
        << kFieldSeparator << failed
        << kFieldSeparator << UrlEncodeField(reason);

    if (SendStateAddonPacket(requester, replyType, "STRATEGY_ACK", payload.str()))
        return;

    std::ostringstream fallbackPayload;
    fallbackPayload << scope
        << kFieldSeparator
        << kFieldSeparator << token
        << kFieldSeparator << stateScope
        << kFieldSeparator << 0
        << kFieldSeparator << 0
        << kFieldSeparator << 0
        << kFieldSeparator << "ACK_TOO_LONG";
    SendStateAddonPacket(requester, replyType, "STRATEGY_ACK", fallbackPayload.str());
}

enum class DeferredOrdinaryWarlockStoneStartResult
{
    NotApplicable,
    Started,
    Failed
};

DeferredOrdinaryWarlockStoneStartResult TryBeginDeferredOrdinaryWarlockStoneSwitch(
    Player* requester,
    Player* bot,
    ChatMsg replyType,
    std::string const& target,
    std::string const& token,
    std::string const& stateScope,
    std::string const& normalizedChanges,
    std::vector<StrategyMutationOperation> const& operations,
    std::string& failureReason);

void RunStrategyMutationCommand(
    Player* requester,
    ChatMsg replyType,
    std::string const& scopeValue,
    std::string const& encodedTarget,
    std::string const& requestToken,
    std::string const& stateScopeValue,
    std::string const& encodedChanges)
{
    std::string const scope = ToUpper(Trim(scopeValue));
    std::string target;
    std::string rawChanges;
    std::string const token = Trim(requestToken);
    std::string const stateScope = ToUpper(Trim(stateScopeValue));
    uint32 matched = 0;
    uint32 succeeded = 0;
    uint32 failed = 0;
    bool botLimitExceeded = false;
    std::string reason = "OK";

    if (!TryUrlDecodeField(encodedTarget, target, kMaxBotNameLength, true) ||
        !TryUrlDecodeField(encodedChanges, rawChanges, kMaxCommandLength, false))
    {
        SendStrategyMutationAck(requester, replyType, scope, "", token, stateScope, 0, 0, 0, "BAD_ENCODING");
        return;
    }

    target = Trim(target);
    std::string normalizedChanges;
    std::vector<StrategyMutationOperation> operations;
    if (!TryNormalizeStrategyChanges(rawChanges, normalizedChanges, operations, reason))
    {
        SendStrategyMutationAck(requester, replyType, scope, target, token, stateScope, 0, 0, 0, reason);
        return;
    }

    if (!ConsumeStrategyMutationRateLimit(requester))
    {
        SendStrategyMutationAck(requester, replyType, scope, target, token, stateScope, 0, 0, 0, "RATE_LIMIT");
        return;
    }

    BotState const botState = stateScope == "C" ? BOT_STATE_COMBAT : BOT_STATE_NON_COMBAT;
    std::string const actionName = stateScope == "C" ? "co" : "nc";

    for (Player* const bot : GetBridgeVisibleBots(requester))
    {
        if (!BotMatchesCombatScope(requester, bot, scope, target))
            continue;

        if (matched >= kMaxStrategyMatchedBots)
        {
            botLimitExceeded = true;
            continue;
        }

        ++matched;

        if (scope == "BOT" && stateScope == "N")
        {
            std::string deferredFailureReason;
            DeferredOrdinaryWarlockStoneStartResult const deferredResult =
                TryBeginDeferredOrdinaryWarlockStoneSwitch(
                    requester,
                    bot,
                    replyType,
                    target,
                    token,
                    stateScope,
                    normalizedChanges,
                    operations,
                    deferredFailureReason);

            if (deferredResult == DeferredOrdinaryWarlockStoneStartResult::Started)
                return;

            if (deferredResult == DeferredOrdinaryWarlockStoneStartResult::Failed)
            {
                SendStrategyMutationAck(
                    requester,
                    replyType,
                    scope,
                    target,
                    token,
                    stateScope,
                    1,
                    0,
                    1,
                    deferredFailureReason.empty() ? "STONE_FAILED" : deferredFailureReason);
                return;
            }
        }

        if (ApplyNativeStrategyMutation(requester, bot, actionName, botState, normalizedChanges, operations))
            ++succeeded;
        else
            ++failed;
    }

    if (matched == 0)
        reason = "NO_MATCH";
    else if (botLimitExceeded)
        reason = "BOT_LIMIT";
    else if (failed > 0 && succeeded > 0)
        reason = "PARTIAL";
    else if (failed > 0)
        reason = "FAILED";

    SendStrategyMutationAck(
        requester,
        replyType,
        scope,
        target,
        token,
        stateScope,
        matched,
        succeeded,
        failed,
        reason);
}

void SendSelfStrategyAck(
    Player* requester,
    ChatMsg replyType,
    std::string const& requestToken,
    std::string const& stateScope,
    std::string const& status,
    std::string const& reason)
{
    std::ostringstream payload;
    payload << requestToken
        << kFieldSeparator << stateScope
        << kFieldSeparator << status
        << kFieldSeparator << UrlEncodeField(reason);

    if (SendStateAddonPacket(requester, replyType, "SELF_STRATEGY_ACK", payload.str()))
        return;

    std::ostringstream fallbackPayload;
    fallbackPayload << requestToken
        << kFieldSeparator << stateScope
        << kFieldSeparator << "ERR"
        << kFieldSeparator << "ACK_TOO_LONG";
    SendStateAddonPacket(requester, replyType, "SELF_STRATEGY_ACK", fallbackPayload.str());
}

enum class DeferredWarlockStoneStartResult
{
    NotApplicable,
    Started,
    Failed
};

struct PendingWarlockStoneSwitch
{
    std::string token;
    std::string stateScope;
    ChatMsg replyType = CHAT_MSG_WHISPER;
    std::string desiredStone;
    std::map<std::string, bool> priorStrategyStates;
    std::set<uint32> expectedEnchantIds;
    bool hadFirestoneStrategy = false;
    bool hadSpellstoneStrategy = false;
    std::size_t applyAttempts = 0;
    bool completionScheduled = false;
    bool applyStarted = false;
};

std::map<std::string, PendingWarlockStoneSwitch> sPendingWarlockStoneSwitches;

bool HasNamedWarlockStoneItem(PlayerbotAI* botAI, std::string const& stoneName)
{
    if (!botAI || !botAI->GetAiObjectContext())
        return false;

    std::vector<Item*> const items =
        botAI->GetAiObjectContext()->GetValue<std::vector<Item*>>("inventory items", stoneName)->Get();
    return !items.empty();
}

bool IsTemporaryWeaponEnchantItem(Item* item)
{
    if (!item)
        return false;

    std::set<uint32> enchantIds;
    CollectCarriedWarlockStoneEnchantIds(item, enchantIds);
    return !enchantIds.empty();
}

bool TryGetRequestedWarlockStoneSwitch(
    PlayerbotAI* botAI,
    std::vector<StrategyMutationOperation> const& operations,
    bool& hadFirestoneStrategy,
    bool& hadSpellstoneStrategy,
    std::string& desiredStone)
{
    desiredStone.clear();
    if (!botAI)
        return false;

    hadFirestoneStrategy = botAI->HasStrategy("firestone", BOT_STATE_NON_COMBAT);
    hadSpellstoneStrategy = botAI->HasStrategy("spellstone", BOT_STATE_NON_COMBAT);

    bool hasFirestoneStrategy = hadFirestoneStrategy;
    bool hasSpellstoneStrategy = hadSpellstoneStrategy;

    for (StrategyMutationOperation const& operation : operations)
    {
        if (operation.name == "firestone")
            hasFirestoneStrategy = operation.enable;
        else if (operation.name == "spellstone")
            hasSpellstoneStrategy = operation.enable;
    }

    return ResolveWarlockStoneDestination(
        hadFirestoneStrategy,
        hadSpellstoneStrategy,
        hasFirestoneStrategy,
        hasSpellstoneStrategy,
        desiredStone);
}

bool RollbackPendingWarlockStoneStrategies(Player* player, PendingWarlockStoneSwitch const& pending)
{
    if (!player)
        return false;

    PlayerbotAI* const botAI = GetBotAI(player);
    if (!botAI)
        return false;

    return RollbackNativeStrategyMutation(
        player,
        botAI,
        "nc",
        BOT_STATE_NON_COMBAT,
        pending.priorStrategyStates);
}

void FinishPendingWarlockStoneSwitch(
    Player* player,
    std::string const& key,
    std::string const& token,
    bool success,
    std::string const& reason)
{
    auto const pendingIt = sPendingWarlockStoneSwitches.find(key);
    if (pendingIt == sPendingWarlockStoneSwitches.end() || pendingIt->second.token != token)
        return;

    PendingWarlockStoneSwitch const pending = pendingIt->second;

    if (!success)
    {
        bool const rollbackSucceeded = RollbackPendingWarlockStoneStrategies(player, pending);
        if (BridgeConsoleLogsEnabled())
        {
            LOG_INFO(
                "playerbots",
                "MultiBotBridge deferred warlock stone strategy rollback player={} requested={} reason={} succeeded={}",
                player ? player->GetName() : key,
                pending.desiredStone,
                reason,
                rollbackSucceeded);
        }
    }

    sPendingWarlockStoneSwitches.erase(pendingIt);

    if (player && player->GetSession())
    {
        SendSelfStrategyAck(
            player,
            pending.replyType,
            pending.token,
            pending.stateScope,
            success ? "OK" : "ERR",
            success ? "APPLIED" : reason);
    }
}

void SchedulePendingWarlockStoneCompletion(Player* player, std::string const& key, std::string const& token);

void CompletePendingWarlockStoneSwitch(Player* player, std::string const& key, std::string const& token)
{
    auto pendingIt = sPendingWarlockStoneSwitches.find(key);
    if (pendingIt == sPendingWarlockStoneSwitches.end() || pendingIt->second.token != token)
        return;

    PendingWarlockStoneSwitch& pending = pendingIt->second;
    ++pending.applyAttempts;

    if (!player || !player->GetSession() || !IsSelfBot(player) || player->getClass() != CLASS_WARLOCK)
    {
        FinishPendingWarlockStoneSwitch(player, key, token, false, "STONE_STATE_INVALID");
        return;
    }

    PlayerbotAI* const botAI = GetBotAI(player);
    if (!botAI || !botAI->GetSecurity() ||
        !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, player))
    {
        FinishPendingWarlockStoneSwitch(player, key, token, false, "STONE_NO_AI");
        return;
    }

    if (player->IsInCombat())
    {
        FinishPendingWarlockStoneSwitch(player, key, token, false, "STONE_COMBAT");
        return;
    }

    Item* const mainHand = player->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND);
    if (!mainHand)
    {
        FinishPendingWarlockStoneSwitch(player, key, token, false, "STONE_NO_MAINHAND");
        return;
    }

    uint32 const currentEnchantId = mainHand->GetEnchantmentId(TEMP_ENCHANTMENT_SLOT);
    if (IsWarlockStoneEnchantForKind(currentEnchantId, pending.desiredStone) ||
        (!pending.expectedEnchantIds.empty() &&
         pending.expectedEnchantIds.find(currentEnchantId) != pending.expectedEnchantIds.end()))
    {
        if (BridgeConsoleLogsEnabled())
        {
            LOG_INFO(
                "playerbots",
                "MultiBotBridge deferred warlock stone enchant verified player={} requested={} enchant={} attempts={}",
                player->GetName(),
                pending.desiredStone,
                currentEnchantId,
                pending.applyAttempts);
        }

        FinishPendingWarlockStoneSwitch(player, key, token, true, "APPLIED");
        return;
    }

    if (pending.applyStarted)
    {
        SchedulePendingWarlockStoneCompletion(player, key, token);
        return;
    }

    if (player->IsNonMeleeSpellCast(false) || !HasNamedWarlockStoneItem(botAI, pending.desiredStone))
    {
        if (pending.applyAttempts < kWarlockStoneSwitchMaxApplyAttempts)
        {
            SchedulePendingWarlockStoneCompletion(player, key, token);
            return;
        }

        FinishPendingWarlockStoneSwitch(player, key, token, false, "STONE_ITEM_NOT_READY");
        return;
    }

    pending.expectedEnchantIds = GetCarriedWarlockStoneEnchantIdsForKind(player, pending.desiredStone);
    if (pending.expectedEnchantIds.empty())
    {
        if (pending.applyAttempts < kWarlockStoneSwitchMaxApplyAttempts)
        {
            SchedulePendingWarlockStoneCompletion(player, key, token);
            return;
        }

        FinishPendingWarlockStoneSwitch(player, key, token, false, "STONE_ENCHANT_ID_NOT_READY");
        return;
    }

    WarlockStoneSwitchResult const result = TryForceWarlockStoneSwitch(
        player,
        player,
        botAI,
        BOT_STATE_NON_COMBAT,
        pending.hadFirestoneStrategy,
        pending.hadSpellstoneStrategy);

    if (result == WarlockStoneSwitchResult::Applied)
    {
        pending.applyStarted = true;
        pending.applyAttempts = 0;

        if (BridgeConsoleLogsEnabled())
        {
            LOG_INFO(
                "playerbots",
                "MultiBotBridge deferred warlock stone apply started player={} requested={} expectedEnchantCount={}",
                player->GetName(),
                pending.desiredStone,
                pending.expectedEnchantIds.size());
        }

        player->m_Events.AddEventAtOffset(
            [player, key, token]()
            {
                auto const pendingIt = sPendingWarlockStoneSwitches.find(key);
                if (pendingIt == sPendingWarlockStoneSwitches.end() ||
                    pendingIt->second.token != token ||
                    !pendingIt->second.applyStarted)
                {
                    return;
                }

                if (BridgeConsoleLogsEnabled())
                {
                    LOG_INFO(
                        "playerbots",
                        "MultiBotBridge deferred warlock stone apply timeout player={} requested={}",
                        player ? player->GetName() : key,
                        pendingIt->second.desiredStone);
                }

                FinishPendingWarlockStoneSwitch(
                    player,
                    key,
                    token,
                    false,
                    "STONE_APPLY_TIMEOUT");
            },
            kWarlockStoneSwitchApplyTimeout);

        SchedulePendingWarlockStoneCompletion(player, key, token);
        return;
    }

    uint32 const refreshedEnchantId = mainHand->GetEnchantmentId(TEMP_ENCHANTMENT_SLOT);
    if (IsWarlockStoneEnchantForKind(refreshedEnchantId, pending.desiredStone))
    {
        FinishPendingWarlockStoneSwitch(player, key, token, true, "APPLIED");
        return;
    }

    if (pending.applyAttempts < kWarlockStoneSwitchMaxApplyAttempts)
    {
        SchedulePendingWarlockStoneCompletion(player, key, token);
        return;
    }

    FinishPendingWarlockStoneSwitch(player, key, token, false, "STONE_APPLY_FAILED");
}
void SchedulePendingWarlockStoneCompletion(Player* player, std::string const& key, std::string const& token)
{
    if (!player)
        return;

    player->m_Events.AddEventAtOffset(
        [player, key, token]()
        {
            CompletePendingWarlockStoneSwitch(player, key, token);
        },
        kWarlockStoneSwitchApplyRetryDelay);
}

void TimeoutPendingWarlockStoneSwitch(Player* player, std::string const& key, std::string const& token)
{
    auto const pendingIt = sPendingWarlockStoneSwitches.find(key);
    if (pendingIt == sPendingWarlockStoneSwitches.end() || pendingIt->second.token != token)
        return;

    if (pendingIt->second.applyStarted)
        return;

    if (BridgeConsoleLogsEnabled())
    {
        LOG_INFO(
            "playerbots",
            "MultiBotBridge deferred warlock stone switch timeout player={} requested={}",
            player ? player->GetName() : key,
            pendingIt->second.desiredStone);
    }

    FinishPendingWarlockStoneSwitch(player, key, token, false, "STONE_CREATE_TIMEOUT");
}

void NotifyPendingWarlockStoneItemCreated(Player* player, Item* item)
{
    if (!player || !item || !IsTemporaryWeaponEnchantItem(item))
        return;

    std::string const key = player->GetName();
    auto pendingIt = sPendingWarlockStoneSwitches.find(key);
    if (pendingIt == sPendingWarlockStoneSwitches.end() || pendingIt->second.completionScheduled)
        return;

    pendingIt->second.completionScheduled = true;

    if (BridgeConsoleLogsEnabled())
    {
        LOG_INFO(
            "playerbots",
            "MultiBotBridge deferred warlock stone item created player={} requested={} itemEntry={}",
            player->GetName(),
            pendingIt->second.desiredStone,
            item->GetEntry());
    }

    SchedulePendingWarlockStoneCompletion(player, key, pendingIt->second.token);
}

void CancelPendingWarlockStoneSwitch(Player* player, std::string const& reason, bool sendAck)
{
    if (!player)
        return;

    std::string const key = player->GetName();
    auto const pendingIt = sPendingWarlockStoneSwitches.find(key);
    if (pendingIt == sPendingWarlockStoneSwitches.end())
        return;

    PendingWarlockStoneSwitch const pending = pendingIt->second;
    bool const rollbackSucceeded = RollbackPendingWarlockStoneStrategies(player, pending);
    sPendingWarlockStoneSwitches.erase(pendingIt);

    if (BridgeConsoleLogsEnabled())
    {
        LOG_INFO(
            "playerbots",
            "MultiBotBridge deferred warlock stone switch cancelled player={} requested={} reason={} rollback={}",
            player->GetName(),
            pending.desiredStone,
            reason,
            rollbackSucceeded);
    }

    if (sendAck && player->GetSession())
    {
        SendSelfStrategyAck(
            player,
            pending.replyType,
            pending.token,
            pending.stateScope,
            "ERR",
            reason);
    }
}

DeferredWarlockStoneStartResult TryBeginDeferredSelfWarlockStoneSwitch(
    Player* requester,
    ChatMsg replyType,
    std::string const& token,
    std::string const& stateScope,
    std::string const& normalizedChanges,
    std::vector<StrategyMutationOperation> const& operations,
    std::string& failureReason)
{
    if (!requester || stateScope != "N" || requester->getClass() != CLASS_WARLOCK)
        return DeferredWarlockStoneStartResult::NotApplicable;

    PlayerbotAI* const botAI = GetBotAI(requester);
    if (!botAI || !botAI->GetSecurity() ||
        !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
    {
        failureReason = "STONE_NO_AI";
        return DeferredWarlockStoneStartResult::Failed;
    }

    std::string const key = requester->GetName();
    auto const existingPendingIt = sPendingWarlockStoneSwitches.find(key);
    if (existingPendingIt != sPendingWarlockStoneSwitches.end())
    {
        PendingWarlockStoneSwitch const& pending = existingPendingIt->second;
        for (StrategyMutationOperation const& operation : operations)
        {
            if (pending.priorStrategyStates.find(operation.name) != pending.priorStrategyStates.end())
            {
                failureReason = "STONE_SWITCH_PENDING";
                return DeferredWarlockStoneStartResult::Failed;
            }
        }
    }

    bool hadFirestoneStrategy = false;
    bool hadSpellstoneStrategy = false;
    std::string desiredStone;
    if (!TryGetRequestedWarlockStoneSwitch(
        botAI,
        operations,
        hadFirestoneStrategy,
        hadSpellstoneStrategy,
        desiredStone))
    {
        return DeferredWarlockStoneStartResult::NotApplicable;
    }

    Item* const mainHand = requester->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND);
    if (!mainHand)
        return DeferredWarlockStoneStartResult::NotApplicable;

    uint32 const currentEnchantId = mainHand->GetEnchantmentId(TEMP_ENCHANTMENT_SLOT);
    if (desiredStone == "none")
        return DeferredWarlockStoneStartResult::NotApplicable;

    if (currentEnchantId && !IsKnownWarlockStoneEnchant(currentEnchantId))
        return DeferredWarlockStoneStartResult::NotApplicable;

    if (HasNamedWarlockStoneItem(botAI, desiredStone))
        return DeferredWarlockStoneStartResult::NotApplicable;

    if (requester->IsInCombat())
    {
        failureReason = "STONE_COMBAT";
        return DeferredWarlockStoneStartResult::Failed;
    }

    if (sPendingWarlockStoneSwitches.size() >= kWarlockStoneSwitchMaxPending)
    {
        failureReason = "STONE_PENDING_LIMIT";
        return DeferredWarlockStoneStartResult::Failed;
    }

    std::map<std::string, bool> const priorStrategyStates =
        CaptureStrategyMutationState(botAI, BOT_STATE_NON_COMBAT, operations);

    if (!botAI->DoSpecificAction("nc", Event("nc", normalizedChanges, requester), true) ||
        !VerifyStrategyMutationResult(botAI, BOT_STATE_NON_COMBAT, operations))
    {
        failureReason = "STONE_STRATEGY_FAILED";
        return DeferredWarlockStoneStartResult::Failed;
    }

    PendingWarlockStoneSwitch pending;
    pending.token = token;
    pending.stateScope = stateScope;
    pending.replyType = replyType;
    pending.desiredStone = desiredStone;
    pending.priorStrategyStates = priorStrategyStates;
    pending.hadFirestoneStrategy = hadFirestoneStrategy;
    pending.hadSpellstoneStrategy = hadSpellstoneStrategy;

    sPendingWarlockStoneSwitches.emplace(key, pending);

    requester->m_Events.AddEventAtOffset(
        [requester, key, token]()
        {
            TimeoutPendingWarlockStoneSwitch(requester, key, token);
        },
        kWarlockStoneSwitchCreateTimeout);

    std::string const createAction = "create " + desiredStone;
    if (!botAI->DoSpecificAction(createAction, Event(), true))
    {
        PendingWarlockStoneSwitch const failedPending = sPendingWarlockStoneSwitches[key];
        sPendingWarlockStoneSwitches.erase(key);
        bool const rollbackSucceeded = RollbackPendingWarlockStoneStrategies(requester, failedPending);

        if (BridgeConsoleLogsEnabled())
        {
            LOG_INFO(
                "playerbots",
                "MultiBotBridge deferred warlock stone create failed player={} requested={} rollback={}",
                requester->GetName(),
                desiredStone,
                rollbackSucceeded);
        }

        failureReason = "STONE_CREATE_FAILED";
        return DeferredWarlockStoneStartResult::Failed;
    }

    if (BridgeConsoleLogsEnabled())
    {
        LOG_INFO(
            "playerbots",
            "MultiBotBridge deferred warlock stone create started player={} requested={} token={}",
            requester->GetName(),
            desiredStone,
            token);
    }

    return DeferredWarlockStoneStartResult::Started;
}


struct PendingOrdinaryWarlockStoneSwitch
{
    ObjectGuid requesterGuid;
    ObjectGuid botGuid;
    uint32 requesterMapId = 0;
    uint32 botMapId = 0;
    std::string target;
    std::string token;
    std::string stateScope;
    ChatMsg replyType = CHAT_MSG_WHISPER;
    std::string desiredStone;
    std::map<std::string, bool> priorStrategyStates;
    std::set<uint32> expectedEnchantIds;
    bool hadFirestoneStrategy = false;
    bool hadSpellstoneStrategy = false;
    std::size_t applyAttempts = 0;
    bool completionScheduled = false;
    bool applyStarted = false;
};

std::map<ObjectGuid, PendingOrdinaryWarlockStoneSwitch> sPendingOrdinaryWarlockStoneSwitches;

Player* FindPendingOrdinaryWarlockStoneBot(Player* requester, PendingOrdinaryWarlockStoneSwitch const& pending)
{
    if (!requester)
        return nullptr;

    for (Player* const visibleBot : GetBridgeVisibleBots(requester))
    {
        if (visibleBot && visibleBot->GetGUID() == pending.botGuid)
            return visibleBot;
    }

    return nullptr;
}

bool RollbackPendingOrdinaryWarlockStoneStrategies(
    Player* requester,
    Player* bot,
    PendingOrdinaryWarlockStoneSwitch const& pending)
{
    if (!bot)
        return false;

    PlayerbotAI* const botAI = GetBotAI(bot);
    if (!botAI)
        return false;

    Player* const eventOwner = requester ? requester : bot;
    return RollbackNativeStrategyMutation(
        eventOwner,
        botAI,
        "nc",
        BOT_STATE_NON_COMBAT,
        pending.priorStrategyStates);
}

void FinishPendingOrdinaryWarlockStoneSwitch(
    Player* bot,
    ObjectGuid const& botGuid,
    std::string const& token,
    bool success,
    std::string const& reason)
{
    auto const pendingIt = sPendingOrdinaryWarlockStoneSwitches.find(botGuid);
    if (pendingIt == sPendingOrdinaryWarlockStoneSwitches.end() || pendingIt->second.token != token)
        return;

    PendingOrdinaryWarlockStoneSwitch const pending = pendingIt->second;
    Player* const requester = ObjectAccessor::FindConnectedPlayer(pending.requesterGuid);

    if (!bot)
        bot = ObjectAccessor::FindPlayer(pending.botGuid);

    if (!success)
    {
        bool const rollbackSucceeded = RollbackPendingOrdinaryWarlockStoneStrategies(requester, bot, pending);
        if (BridgeConsoleLogsEnabled())
        {
            LOG_INFO(
                "playerbots",
                "MultiBotBridge deferred ordinary warlock stone strategy rollback requester={} bot={} requested={} reason={} succeeded={}",
                requester ? requester->GetName() : "<offline>",
                bot ? bot->GetName() : pending.target,
                pending.desiredStone,
                reason,
                rollbackSucceeded);
        }
    }

    sPendingOrdinaryWarlockStoneSwitches.erase(pendingIt);

    if (requester && requester->GetSession())
    {
        SendStrategyMutationAck(
            requester,
            pending.replyType,
            "BOT",
            pending.target,
            pending.token,
            pending.stateScope,
            1,
            success ? 1 : 0,
            success ? 0 : 1,
            success ? "APPLIED" : reason);
    }
}

void SchedulePendingOrdinaryWarlockStoneCompletion(
    Player* bot,
    ObjectGuid const& botGuid,
    std::string const& token);

void CompletePendingOrdinaryWarlockStoneSwitch(
    Player* bot,
    ObjectGuid const& botGuid,
    std::string const& token)
{
    auto pendingIt = sPendingOrdinaryWarlockStoneSwitches.find(botGuid);
    if (pendingIt == sPendingOrdinaryWarlockStoneSwitches.end() || pendingIt->second.token != token)
        return;

    PendingOrdinaryWarlockStoneSwitch& pending = pendingIt->second;
    ++pending.applyAttempts;

    Player* const requester = ObjectAccessor::FindConnectedPlayer(pending.requesterGuid);
    if (!requester || !requester->GetSession())
    {
        FinishPendingOrdinaryWarlockStoneSwitch(bot, botGuid, token, false, "STONE_REQUESTER_OFFLINE");
        return;
    }

    if (!bot || bot->GetGUID() != pending.botGuid || !bot->IsInWorld() || bot->getClass() != CLASS_WARLOCK)
    {
        FinishPendingOrdinaryWarlockStoneSwitch(bot, botGuid, token, false, "STONE_STATE_INVALID");
        return;
    }

    if (requester->GetMapId() != pending.requesterMapId || bot->GetMapId() != pending.botMapId)
    {
        FinishPendingOrdinaryWarlockStoneSwitch(bot, botGuid, token, false, "STONE_MAP_CHANGED");
        return;
    }

    Player* const visibleBot = FindPendingOrdinaryWarlockStoneBot(requester, pending);
    if (!visibleBot || visibleBot != bot)
    {
        FinishPendingOrdinaryWarlockStoneSwitch(bot, botGuid, token, false, "STONE_BOT_NOT_VISIBLE");
        return;
    }

    PlayerbotAI* const botAI = GetBotAI(bot);
    if (!botAI || !botAI->GetSecurity() ||
        !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
    {
        FinishPendingOrdinaryWarlockStoneSwitch(bot, botGuid, token, false, "STONE_NO_AI");
        return;
    }

    if (bot->IsInCombat())
    {
        FinishPendingOrdinaryWarlockStoneSwitch(bot, botGuid, token, false, "STONE_COMBAT");
        return;
    }

    Item* const mainHand = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND);
    if (!mainHand)
    {
        FinishPendingOrdinaryWarlockStoneSwitch(bot, botGuid, token, false, "STONE_NO_MAINHAND");
        return;
    }

    uint32 const currentEnchantId = mainHand->GetEnchantmentId(TEMP_ENCHANTMENT_SLOT);

    if (IsWarlockStoneEnchantForKind(currentEnchantId, pending.desiredStone) ||
        (!pending.expectedEnchantIds.empty() &&
         pending.expectedEnchantIds.find(currentEnchantId) != pending.expectedEnchantIds.end()))
    {
        if (BridgeConsoleLogsEnabled())
        {
            LOG_INFO(
                "playerbots",
                "MultiBotBridge deferred ordinary warlock stone enchant verified requester={} bot={} requested={} enchant={} attempts={}",
                requester->GetName(),
                bot->GetName(),
                pending.desiredStone,
                currentEnchantId,
                pending.applyAttempts);
        }

        FinishPendingOrdinaryWarlockStoneSwitch(bot, botGuid, token, true, "APPLIED");
        return;
    }

    if (pending.applyStarted)
    {
        SchedulePendingOrdinaryWarlockStoneCompletion(bot, botGuid, token);
        return;
    }

    if (bot->IsNonMeleeSpellCast(false) || !HasNamedWarlockStoneItem(botAI, pending.desiredStone))
    {
        if (pending.applyAttempts < kWarlockStoneSwitchMaxApplyAttempts)
        {
            SchedulePendingOrdinaryWarlockStoneCompletion(bot, botGuid, token);
            return;
        }

        FinishPendingOrdinaryWarlockStoneSwitch(bot, botGuid, token, false, "STONE_ITEM_NOT_READY");
        return;
    }

    pending.expectedEnchantIds = GetCarriedWarlockStoneEnchantIdsForKind(bot, pending.desiredStone);
    if (pending.expectedEnchantIds.empty())
    {
        if (pending.applyAttempts < kWarlockStoneSwitchMaxApplyAttempts)
        {
            SchedulePendingOrdinaryWarlockStoneCompletion(bot, botGuid, token);
            return;
        }

        FinishPendingOrdinaryWarlockStoneSwitch(bot, botGuid, token, false, "STONE_ENCHANT_ID_NOT_READY");
        return;
    }

    WarlockStoneSwitchResult const result = TryForceWarlockStoneSwitch(
        requester,
        bot,
        botAI,
        BOT_STATE_NON_COMBAT,
        pending.hadFirestoneStrategy,
        pending.hadSpellstoneStrategy);

    if (result == WarlockStoneSwitchResult::Applied)
    {
        pending.applyStarted = true;
        pending.applyAttempts = 0;

        if (BridgeConsoleLogsEnabled())
        {
            LOG_INFO(
                "playerbots",
                "MultiBotBridge deferred ordinary warlock stone apply started requester={} bot={} requested={} expectedEnchantCount={}",
                requester->GetName(),
                bot->GetName(),
                pending.desiredStone,
                pending.expectedEnchantIds.size());
        }

        bot->m_Events.AddEventAtOffset(
            [bot, botGuid, token]()
            {
                auto const pendingIt = sPendingOrdinaryWarlockStoneSwitches.find(botGuid);
                if (pendingIt == sPendingOrdinaryWarlockStoneSwitches.end() ||
                    pendingIt->second.token != token ||
                    !pendingIt->second.applyStarted)
                {
                    return;
                }

                if (BridgeConsoleLogsEnabled())
                {
                    LOG_INFO(
                        "playerbots",
                        "MultiBotBridge deferred ordinary warlock stone apply timeout bot={} requested={}",
                        bot ? bot->GetName() : pendingIt->second.target,
                        pendingIt->second.desiredStone);
                }

                FinishPendingOrdinaryWarlockStoneSwitch(
                    bot,
                    botGuid,
                    token,
                    false,
                    "STONE_APPLY_TIMEOUT");
            },
            kWarlockStoneSwitchApplyTimeout);

        SchedulePendingOrdinaryWarlockStoneCompletion(bot, botGuid, token);
        return;
    }

    uint32 const refreshedEnchantId = mainHand->GetEnchantmentId(TEMP_ENCHANTMENT_SLOT);
    if (IsWarlockStoneEnchantForKind(refreshedEnchantId, pending.desiredStone))
    {
        FinishPendingOrdinaryWarlockStoneSwitch(bot, botGuid, token, true, "APPLIED");
        return;
    }

    if (pending.applyAttempts < kWarlockStoneSwitchMaxApplyAttempts)
    {
        SchedulePendingOrdinaryWarlockStoneCompletion(bot, botGuid, token);
        return;
    }

    FinishPendingOrdinaryWarlockStoneSwitch(bot, botGuid, token, false, "STONE_APPLY_FAILED");
}

void SchedulePendingOrdinaryWarlockStoneCompletion(
    Player* bot,
    ObjectGuid const& botGuid,
    std::string const& token)
{
    if (!bot)
        return;

    bot->m_Events.AddEventAtOffset(
        [bot, botGuid, token]()
        {
            CompletePendingOrdinaryWarlockStoneSwitch(bot, botGuid, token);
        },
        kWarlockStoneSwitchApplyRetryDelay);
}

void TimeoutPendingOrdinaryWarlockStoneSwitch(
    Player* bot,
    ObjectGuid const& botGuid,
    std::string const& token)
{
    auto const pendingIt = sPendingOrdinaryWarlockStoneSwitches.find(botGuid);
    if (pendingIt == sPendingOrdinaryWarlockStoneSwitches.end() || pendingIt->second.token != token)
        return;

    if (pendingIt->second.applyStarted)
        return;

    if (BridgeConsoleLogsEnabled())
    {
        LOG_INFO(
            "playerbots",
            "MultiBotBridge deferred ordinary warlock stone create timeout bot={} requested={}",
            bot ? bot->GetName() : pendingIt->second.target,
            pendingIt->second.desiredStone);
    }

    FinishPendingOrdinaryWarlockStoneSwitch(
        bot,
        botGuid,
        token,
        false,
        "STONE_CREATE_TIMEOUT");
}

void NotifyPendingOrdinaryWarlockStoneItemCreated(Player* player, Item* item)
{
    if (!player || !item || !IsTemporaryWeaponEnchantItem(item))
        return;

    ObjectGuid const botGuid = player->GetGUID();
    auto pendingIt = sPendingOrdinaryWarlockStoneSwitches.find(botGuid);
    if (pendingIt == sPendingOrdinaryWarlockStoneSwitches.end() || pendingIt->second.completionScheduled)
        return;

    pendingIt->second.completionScheduled = true;

    if (BridgeConsoleLogsEnabled())
    {
        LOG_INFO(
            "playerbots",
            "MultiBotBridge deferred ordinary warlock stone item created bot={} requested={} itemEntry={}",
            player->GetName(),
            pendingIt->second.desiredStone,
            item->GetEntry());
    }

    SchedulePendingOrdinaryWarlockStoneCompletion(player, botGuid, pendingIt->second.token);
}

void CancelPendingOrdinaryWarlockStoneSwitchesForPlayer(
    Player* player,
    std::string const& reason,
    bool sendAckToChangingRequester)
{
    if (!player)
        return;

    ObjectGuid const playerGuid = player->GetGUID();
    std::vector<ObjectGuid> affectedBotGuids;

    for (auto const& entry : sPendingOrdinaryWarlockStoneSwitches)
    {
        PendingOrdinaryWarlockStoneSwitch const& pending = entry.second;
        if (pending.botGuid == playerGuid || pending.requesterGuid == playerGuid)
            affectedBotGuids.push_back(entry.first);
    }

    for (ObjectGuid const& botGuid : affectedBotGuids)
    {
        auto const pendingIt = sPendingOrdinaryWarlockStoneSwitches.find(botGuid);
        if (pendingIt == sPendingOrdinaryWarlockStoneSwitches.end())
            continue;

        PendingOrdinaryWarlockStoneSwitch const pending = pendingIt->second;
        Player* const requester =
            pending.requesterGuid == playerGuid ? player : ObjectAccessor::FindConnectedPlayer(pending.requesterGuid);
        Player* const bot =
            pending.botGuid == playerGuid ? player : ObjectAccessor::FindPlayer(pending.botGuid);

        bool const rollbackSucceeded = RollbackPendingOrdinaryWarlockStoneStrategies(requester, bot, pending);
        sPendingOrdinaryWarlockStoneSwitches.erase(pendingIt);

        if (BridgeConsoleLogsEnabled())
        {
            LOG_INFO(
                "playerbots",
                "MultiBotBridge deferred ordinary warlock stone switch cancelled requester={} bot={} requested={} reason={} rollback={}",
                requester ? requester->GetName() : "<offline>",
                bot ? bot->GetName() : pending.target,
                pending.desiredStone,
                reason,
                rollbackSucceeded);
        }

        bool const requesterIsChangingPlayer = pending.requesterGuid == playerGuid;
        bool const shouldSendAck = requester && requester->GetSession() &&
            (!requesterIsChangingPlayer || sendAckToChangingRequester);

        if (shouldSendAck)
        {
            SendStrategyMutationAck(
                requester,
                pending.replyType,
                "BOT",
                pending.target,
                pending.token,
                pending.stateScope,
                1,
                0,
                1,
                reason);
        }
    }
}

DeferredOrdinaryWarlockStoneStartResult TryBeginDeferredOrdinaryWarlockStoneSwitch(
    Player* requester,
    Player* bot,
    ChatMsg replyType,
    std::string const& target,
    std::string const& token,
    std::string const& stateScope,
    std::string const& normalizedChanges,
    std::vector<StrategyMutationOperation> const& operations,
    std::string& failureReason)
{
    if (!requester || !bot || stateScope != "N" || bot->getClass() != CLASS_WARLOCK)
        return DeferredOrdinaryWarlockStoneStartResult::NotApplicable;

    PlayerbotAI* const botAI = GetBotAI(bot);
    if (!botAI || !botAI->GetSecurity() ||
        !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
    {
        failureReason = "STONE_NO_AI";
        return DeferredOrdinaryWarlockStoneStartResult::Failed;
    }

    ObjectGuid const botGuid = bot->GetGUID();
    auto const existingPendingIt = sPendingOrdinaryWarlockStoneSwitches.find(botGuid);
    if (existingPendingIt != sPendingOrdinaryWarlockStoneSwitches.end())
    {
        PendingOrdinaryWarlockStoneSwitch const& pending = existingPendingIt->second;
        for (StrategyMutationOperation const& operation : operations)
        {
            if (pending.priorStrategyStates.find(operation.name) != pending.priorStrategyStates.end())
            {
                failureReason = "STONE_SWITCH_PENDING";
                return DeferredOrdinaryWarlockStoneStartResult::Failed;
            }
        }
    }

    bool hadFirestoneStrategy = false;
    bool hadSpellstoneStrategy = false;
    std::string desiredStone;
    if (!TryGetRequestedWarlockStoneSwitch(
        botAI,
        operations,
        hadFirestoneStrategy,
        hadSpellstoneStrategy,
        desiredStone))
    {
        return DeferredOrdinaryWarlockStoneStartResult::NotApplicable;
    }

    Item* const mainHand = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND);
    if (!mainHand)
        return DeferredOrdinaryWarlockStoneStartResult::NotApplicable;

    uint32 const currentEnchantId = mainHand->GetEnchantmentId(TEMP_ENCHANTMENT_SLOT);
    if (desiredStone == "none")
        return DeferredOrdinaryWarlockStoneStartResult::NotApplicable;

    if (currentEnchantId && !IsKnownWarlockStoneEnchant(currentEnchantId))
        return DeferredOrdinaryWarlockStoneStartResult::NotApplicable;

    bool const desiredStoneAlreadyCarried = HasNamedWarlockStoneItem(botAI, desiredStone);

    if (bot->IsInCombat())
    {
        failureReason = "STONE_COMBAT";
        return DeferredOrdinaryWarlockStoneStartResult::Failed;
    }

    if (sPendingOrdinaryWarlockStoneSwitches.size() >= kWarlockStoneSwitchMaxPending)
    {
        failureReason = "STONE_PENDING_LIMIT";
        return DeferredOrdinaryWarlockStoneStartResult::Failed;
    }

    std::map<std::string, bool> const priorStrategyStates =
        CaptureStrategyMutationState(botAI, BOT_STATE_NON_COMBAT, operations);

    if (!botAI->DoSpecificAction("nc", Event("nc", normalizedChanges, requester), true) ||
        !VerifyStrategyMutationResult(botAI, BOT_STATE_NON_COMBAT, operations))
    {
        failureReason = "STONE_STRATEGY_FAILED";
        return DeferredOrdinaryWarlockStoneStartResult::Failed;
    }

    PendingOrdinaryWarlockStoneSwitch pending;
    pending.requesterGuid = requester->GetGUID();
    pending.botGuid = botGuid;
    pending.requesterMapId = requester->GetMapId();
    pending.botMapId = bot->GetMapId();
    pending.target = target;
    pending.token = token;
    pending.stateScope = stateScope;
    pending.replyType = replyType;
    pending.desiredStone = desiredStone;
    pending.priorStrategyStates = priorStrategyStates;
    pending.hadFirestoneStrategy = hadFirestoneStrategy;
    pending.hadSpellstoneStrategy = hadSpellstoneStrategy;

    sPendingOrdinaryWarlockStoneSwitches.emplace(botGuid, pending);

    bot->m_Events.AddEventAtOffset(
        [bot, botGuid, token]()
        {
            TimeoutPendingOrdinaryWarlockStoneSwitch(bot, botGuid, token);
        },
        kWarlockStoneSwitchCreateTimeout);

    if (desiredStoneAlreadyCarried)
    {
        auto pendingIt = sPendingOrdinaryWarlockStoneSwitches.find(botGuid);
        if (pendingIt == sPendingOrdinaryWarlockStoneSwitches.end() || pendingIt->second.token != token)
        {
            failureReason = "STONE_PENDING_STATE_LOST";
            return DeferredOrdinaryWarlockStoneStartResult::Failed;
        }

        pendingIt->second.completionScheduled = true;

        if (BridgeConsoleLogsEnabled())
        {
            LOG_INFO(
                "playerbots",
                "MultiBotBridge deferred ordinary warlock stone existing item scheduled requester={} bot={} requested={} token={}",
                requester->GetName(),
                bot->GetName(),
                desiredStone,
                token);
        }

        SchedulePendingOrdinaryWarlockStoneCompletion(bot, botGuid, token);
        return DeferredOrdinaryWarlockStoneStartResult::Started;
    }

    std::string const createAction = "create " + desiredStone;
    if (!botAI->DoSpecificAction(createAction, Event(), true))
    {
        auto const failedPendingIt = sPendingOrdinaryWarlockStoneSwitches.find(botGuid);
        PendingOrdinaryWarlockStoneSwitch const failedPending = failedPendingIt->second;
        sPendingOrdinaryWarlockStoneSwitches.erase(failedPendingIt);
        bool const rollbackSucceeded =
            RollbackPendingOrdinaryWarlockStoneStrategies(requester, bot, failedPending);

        if (BridgeConsoleLogsEnabled())
        {
            LOG_INFO(
                "playerbots",
                "MultiBotBridge deferred ordinary warlock stone create failed requester={} bot={} requested={} rollback={}",
                requester->GetName(),
                bot->GetName(),
                desiredStone,
                rollbackSucceeded);
        }

        failureReason = "STONE_CREATE_FAILED";
        return DeferredOrdinaryWarlockStoneStartResult::Failed;
    }

    if (BridgeConsoleLogsEnabled())
    {
        LOG_INFO(
            "playerbots",
            "MultiBotBridge deferred ordinary warlock stone create started requester={} bot={} requested={} token={}",
            requester->GetName(),
            bot->GetName(),
            desiredStone,
            token);
    }

    return DeferredOrdinaryWarlockStoneStartResult::Started;
}

bool IsAllowedSelfCombatStrategyForClass(Player* requester, std::string const& name)
{
    if (name == "dps assist"
        || name == "dps aoe"
        || name == "tank assist"
        || name == "avoid aoe"
        || name == "save mana"
        || name == "threat"
        || name == "behind"
        || name == "focus")
    {
        return true;
    }

    if (!requester)
        return false;

    switch (requester->getClass())
    {
        case CLASS_DEATH_KNIGHT:
            return name == "blood"
                || name == "frost"
                || name == "frost aoe"
                || name == "tank face"
                || name == "unholy"
                || name == "unholy aoe";
        case CLASS_DRUID:
            return name == "aoe"
                || name == "balance"
                || name == "bear"
                || name == "cat"
                || name == "healer dps"
                || name == "offheal"
                || name == "resto"
                || name == "tank face";
        case CLASS_HUNTER:
            return name == "aoe"
                || name == "bdps"
                || name == "bm"
                || name == "bspeed"
                || name == "mm"
                || name == "rnature"
                || name == "surv"
                || name == "trap weave";
        case CLASS_MAGE:
            return name == "aoe"
                || name == "arcane"
                || name == "fire"
                || name == "firestarter"
                || name == "frost"
                || name == "frostfire";
        case CLASS_PALADIN:
            return name == "baoe"
                || name == "barmor"
                || name == "bcast"
                || name == "bspeed"
                || name == "dps"
                || name == "heal"
                || name == "healer dps"
                || name == "offheal"
                || name == "rfire"
                || name == "rfrost"
                || name == "rshadow"
                || name == "tank"
                || name == "tank face";
        case CLASS_PRIEST:
            return name == "heal"
                || name == "healer dps"
                || name == "holy dps"
                || name == "holy heal"
                || name == "shadow"
                || name == "shadow aoe"
                || name == "shadow debuff";
        case CLASS_ROGUE:
            return name == "boost"
                || name == "dps"
                || name == "stealthed";
        case CLASS_SHAMAN:
            return name == "aoe"
                || name == "cleansing"
                || name == "cure"
                || name == "earthbind"
                || name == "ele"
                || name == "enh"
                || name == "fire resistance"
                || name == "flametongue"
                || name == "frost resistance"
                || name == "grounding"
                || name == "healer dps"
                || name == "healing stream"
                || name == "magma"
                || name == "mana spring"
                || name == "nature resistance"
                || name == "resto"
                || name == "searing"
                || name == "stoneskin"
                || name == "strength of earth"
                || name == "tremor"
                || name == "windfury"
                || name == "wrath"
                || name == "wrath of air";
        case CLASS_WARLOCK:
            return name == "curse of agony"
                || name == "curse of doom"
                || name == "curse of elements"
                || name == "curse of exhaustion"
                || name == "curse of tongues"
                || name == "curse of weakness"
                || name == "meta melee"
                || name == "tank";
        case CLASS_WARRIOR:
            return name == "tank"
                || name == "tank face";
        default:
            return false;
    }
}

bool IsAllowedSelfStrategyFoundationMutation(
    Player* requester,
    BotState botState,
    std::vector<StrategyMutationOperation> const& operations,
    std::string& reason)
{
    if (botState == BOT_STATE_NON_COMBAT)
    {
        for (StrategyMutationOperation const& operation : operations)
        {
            bool allowed = operation.name == "food"
                || operation.name == "loot"
                || operation.name == "gather"
                || (operation.name == "mount" && !operation.enable);

            if (!allowed && requester)
            {
                switch (requester->getClass())
                {
                    case CLASS_DRUID:
                        allowed = operation.name == "buff";
                        break;
                    case CLASS_HUNTER:
                        allowed = operation.name == "rnature"
                            || operation.name == "bspeed"
                            || operation.name == "bdps";
                        break;
                    case CLASS_MAGE:
                        allowed = operation.name == "bmana"
                            || operation.name == "bdps";
                        break;
                    case CLASS_PALADIN:
                        allowed = operation.name == "bsanc"
                            || operation.name == "bwisdom"
                            || operation.name == "bkings"
                            || operation.name == "bmight"
                            || operation.name == "bspeed"
                            || operation.name == "rfire"
                            || operation.name == "rfrost"
                            || operation.name == "rshadow"
                            || operation.name == "baoe"
                            || operation.name == "barmor"
                            || operation.name == "bcast";
                        break;
                    case CLASS_PRIEST:
                        allowed = operation.name == "buff"
                            || operation.name == "rshadow";
                        break;
                    case CLASS_ROGUE:
                        allowed = operation.name == "stealth";
                        break;
                    default:
                        break;
                }
            }
            if (!allowed && requester && requester->getClass() == CLASS_WARLOCK)
            {
                allowed = operation.name == "imp"
                    || operation.name == "voidwalker"
                    || operation.name == "succubus"
                    || operation.name == "felhunter"
                    || operation.name == "felguard"
                    || operation.name == "ss self"
                    || operation.name == "ss master"
                    || operation.name == "ss tank"
                    || operation.name == "ss healer"
                    || operation.name == "spellstone"
                    || operation.name == "firestone";
            }

            if (!allowed)
            {
                reason = "UNSUPPORTED_STRATEGY";
                return false;
            }
        }

        return true;
    }

    if (botState != BOT_STATE_COMBAT)
    {
        reason = "UNSUPPORTED_STATE";
        return false;
    }

    for (StrategyMutationOperation const& operation : operations)
    {
        if (!IsAllowedSelfCombatStrategyForClass(requester, operation.name))
        {
            reason = "UNSUPPORTED_STRATEGY";
            return false;
        }
    }

    return true;
}

void SendSelfActionAck(
    Player* requester,
    ChatMsg replyType,
    std::string const& requestToken,
    std::string const& action,
    bool ok,
    std::string const& reason)
{
    if (!requester)
        return;

    std::ostringstream payload;
    payload << requestToken
        << kFieldSeparator << action
        << kFieldSeparator << (ok ? "OK" : "ERR")
        << kFieldSeparator << UrlEncodeField(reason);

    if (SendStateAddonPacket(requester, replyType, "SELF_ACTION_ACK", payload.str()))
        return;

    std::ostringstream fallbackPayload;
    fallbackPayload << requestToken
        << kFieldSeparator << action
        << kFieldSeparator << "ERR"
        << kFieldSeparator << "ACK_TOO_LONG";
    SendStateAddonPacket(requester, replyType, "SELF_ACTION_ACK", fallbackPayload.str());
}

// MB_AUTOGEAR_OPTIONS_V1_BEGIN
// Ordinary bots only. Preparation never mutates gear; APPLY consumes its plan first.
struct AutogearPlan
{
    std::string token, botName, mode;
    uint64 botGuid = 0;
    uint32 value = 0, quality = 0, ilvl = 0, qualityCap = 0, ilvlCap = 0;
    uint32 requesterMap = 0, botMap = 0;
    bool reset = false, secondChance = false;
    std::vector<uint64> worn;
    std::chrono::steady_clock::time_point created;
};
struct AutogearResult
{
    std::string token, reason;
    bool ok = false;
    uint32 changed = 0, empty = 0;
};
struct AutogearRequesterState
{
    AutogearPlan plan;
    std::deque<AutogearResult> results;
    uint32 reads = 0;
    std::chrono::steady_clock::time_point readStart, seen;
};
std::map<uint64, AutogearRequesterState> gAutogearRequesters;
std::map<uint64, std::chrono::steady_clock::time_point> gAutogearBotCooldowns;

void SendAutogearReply(Player* requester, ChatMsg replyType, char const* opcode,
    std::string const& token, bool ok, std::string const& reason,
    uint32 first = 0, uint32 second = 0, int reset = -1)
{
    std::ostringstream payload;
    payload << token << '~' << (ok ? "OK" : "ERR") << '~' << reason << '~' << first << '~' << second;
    if (reset >= 0)
        payload << '~' << reset;
    SendAddonPacket(requester, replyType, opcode, payload.str());
}

AutogearRequesterState* GetAutogearRequesterState(Player* requester)
{
    auto const now = std::chrono::steady_clock::now();
    for (auto it = gAutogearRequesters.begin(); it != gAutogearRequesters.end();)
    {
        if (now - it->second.seen > std::chrono::minutes(5))
            it = gAutogearRequesters.erase(it);
        else
            ++it;
    }
    uint64 const key = requester->GetGUID().GetCounter();
    auto found = gAutogearRequesters.find(key);
    if (found == gAutogearRequesters.end())
    {
        if (gAutogearRequesters.size() >= 512)
            return nullptr;
        found = gAutogearRequesters.emplace(key, AutogearRequesterState{}).first;
        found->second.readStart = now;
    }
    found->second.seen = now;
    return &found->second;
}

std::vector<uint64> AutogearWornSnapshot(Player* bot)
{
    std::vector<uint64> result;
    for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
    {
        if (slot == EQUIPMENT_SLOT_BODY || slot == EQUIPMENT_SLOT_TABARD)
            continue;
        Item* const item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
        result.push_back(item ? item->GetGUID().GetCounter() : 0);
    }
    return result;
}

bool ResolveAutogearTarget(Player* requester, std::string const& name, Player*& bot,
    uint32& qualityCap, uint32& ilvlCap, std::string& reason)
{
    bot = FindBotByName(requester, name);
    if (!bot || bot == requester)
        reason = "NO_BOT";
    else if (!requester->IsInWorld() || !bot->IsInWorld() || !bot->GetSession())
        reason = "NOT_IN_WORLD";
    else if (!bot->IsAlive())
        reason = "DEAD";
    else if (bot->IsInCombat())
        reason = "IN_COMBAT";
    else if (bot->GetLevel() < 5)
        reason = "LEVEL_TOO_LOW";
    else
    {
        PlayerbotAI* const ai = GetBotAI(bot);
        if (!ai || !ai->GetSecurity() ||
            !ai->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
            reason = "FORBIDDEN";
        else if (!PLAYERBOT_CONFIG(AutoGearCommand, autoGearCommand))
            reason = "DISABLED";
        else if (!PLAYERBOT_CONFIG(AutoGearCommandAltBots, autoGearCommandAltBots) &&
            !sPlayerbotAIConfig.IsInRandomAccountList(bot->GetSession()->GetAccountId()))
            reason = "ALT_BOT_REFUSED";
        else if (PLAYERBOT_CONFIG(AutoGearQualityLimit, autoGearQualityLimit) < 1 || PLAYERBOT_CONFIG(AutoGearQualityLimit, autoGearQualityLimit) > 7 ||
            PLAYERBOT_CONFIG(AutoGearScoreLimit, autoGearScoreLimit) < 0 || PLAYERBOT_CONFIG(AutoGearScoreLimit, autoGearScoreLimit) > 99999)
            reason = "BAD_CONFIG";
        else
        {
            qualityCap = static_cast<uint32>(PLAYERBOT_CONFIG(AutoGearQualityLimit, autoGearQualityLimit));
            ilvlCap = static_cast<uint32>(PLAYERBOT_CONFIG(AutoGearScoreLimit, autoGearScoreLimit));
            return true;
        }
    }
    return false;
}

bool ResolveAutogearOptions(Player* requester, std::string const& mode, uint32 value,
    uint32 qualityCap, uint32 ilvlCap, uint32& quality, uint32& ilvl, std::string& reason)
{
    quality = qualityCap;
    ilvl = ilvlCap;
    if (mode == "DEFAULT" && value == 0)
        return true;
    if (mode == "QUALITY" && value >= 1 && value <= 7)
    {
        quality = std::min(value, qualityCap);
        return true;
    }
    uint32 requested = value;
    if (mode == "MATCH" && value == 0)
    {
        uint32 sum = 0, count = 0;
        // The reference is the authenticated requester, not an arbitrary client iLvl or bot master.
        for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
        {
            if (slot == EQUIPMENT_SLOT_BODY || slot == EQUIPMENT_SLOT_TABARD)
                continue;
            if (Item* const item = requester->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
            {
                if (!item->GetTemplate())
                    continue;
                sum += item->GetTemplate()->ItemLevel;
                ++count;
            }
        }
        requested = count ? sum / count : 0;
        if (!requested)
        {
            reason = "NO_REFERENCE_GEAR";
            return false;
        }
    }
    else if (mode != "ILVL" || value < 6 || value > 99999)
    {
        reason = "BAD_ARGUMENT";
        return false;
    }
    ilvl = ilvlCap ? std::min(requested, ilvlCap) : requested;
    return true;
}

bool ConsumeAutogearBotCooldown(uint64 guid)
{
    auto const now = std::chrono::steady_clock::now();
    for (auto it = gAutogearBotCooldowns.begin(); it != gAutogearBotCooldowns.end();)
    {
        if (now - it->second >= std::chrono::seconds(10))
            it = gAutogearBotCooldowns.erase(it);
        else
            ++it;
    }
    if (gAutogearBotCooldowns.count(guid) || gAutogearBotCooldowns.size() >= 2048)
        return false;
    gAutogearBotCooldowns.emplace(guid, now);
    return true;
}

void ApplyPreparedAutogear(Player* requester, ChatMsg replyType,
    AutogearRequesterState& state, std::string const& token)
{
    for (AutogearResult const& result : state.results)
    {
        if (result.token == token)
        {
            SendAutogearReply(requester, replyType, "AUTOGEAR_RESULT", token,
                result.ok, result.reason, result.changed, result.empty);
            return;
        }
    }
    if (state.plan.token != token)
    {
        SendAutogearReply(requester, replyType, "AUTOGEAR_RESULT", token, false, "PLAN_EXPIRED");
        return;
    }
    AutogearPlan const plan = state.plan;
    state.plan = AutogearPlan{};
    // Record consumption before any factory/destruction call, even if execution fails.
    AutogearResult result;
    result.token = token;
    result.reason = "EXECUTION_FAILED";
    state.results.push_back(result);
    while (state.results.size() > 128)
        state.results.pop_front();

    Player* bot = nullptr;
    uint32 qualityCap = 0, ilvlCap = 0, quality = 0, ilvl = 0;
    if (std::chrono::steady_clock::now() - plan.created > std::chrono::seconds(30))
        result.reason = "PLAN_EXPIRED";
    else if (!ResolveAutogearTarget(requester, plan.botName, bot, qualityCap, ilvlCap, result.reason))
    {
        // The resolver reports the authoritative refusal.
    }
    else if (bot->GetGUID().GetCounter() != plan.botGuid || bot->GetMapId() != plan.botMap ||
        requester->GetMapId() != plan.requesterMap || AutogearWornSnapshot(bot) != plan.worn)
        result.reason = "TARGET_CHANGED";
    else if (!ResolveAutogearOptions(requester, plan.mode, plan.value, qualityCap, ilvlCap, quality, ilvl, result.reason))
    {
        // No mutation after an invalid reference or argument.
    }
    else if (quality != plan.quality || ilvl != plan.ilvl || qualityCap != plan.qualityCap ||
        ilvlCap != plan.ilvlCap || PLAYERBOT_CONFIG(TwoRoundsGearInit, twoRoundsGearInit) != plan.secondChance)
        result.reason = "PLAN_CHANGED";
    else if (!ConsumeAutogearBotCooldown(plan.botGuid))
        result.reason = "COOLDOWN";
    else
    {
        try
        {
            if (plan.reset)
                PlayerbotFactory::DestroyEquippedGear(bot);
            PlayerbotFactory::AutoGear(bot, quality, ilvl, !plan.reset,
                plan.reset && plan.secondChance);
            auto const after = AutogearWornSnapshot(bot);
            for (std::size_t i = 0; i < after.size(); ++i)
            {
                if (after[i] != plan.worn[i])
                    ++result.changed;
                if (!after[i])
                    ++result.empty;
            }
            result.ok = true;
            result.reason = "COMPLETED";
        }
        catch (...)
        {
            // Gear changes are not transactional. Never retry a partially executed reset.
            result.reason = "EXECUTION_FAILED";
        }
    }
    state.results.back() = result;
    SendAutogearReply(requester, replyType, "AUTOGEAR_RESULT", token,
        result.ok, result.reason, result.changed, result.empty);
}

bool HandleAutogearRequest(Player* requester, ChatMsg replyType,
    std::vector<std::string> const& fields)
{
    // HandleBridgeOpcode matches the request type case-insensitively, so this has to as well.
    std::string const type = ToUpper(Trim(fields[0]));
    std::string const token = GetSafeErrorToken(fields, 1);
    std::size_t const expected = type == "AUTOGEAR_INFO" ? 3 : (type == "AUTOGEAR_PLAN" ? 6 : 2);
    if (fields.size() != expected)
        return SendProtocolError(requester, replyType, "RUN", type, token, "BAD_FIELD_COUNT");
    if (!IsValidRequestToken(fields[1]))
        return SendProtocolError(requester, replyType, "RUN", type, "", "BAD_TOKEN");
    if (!requester || !requester->GetSession() || !requester->IsInWorld())
        return SendProtocolError(requester, replyType, "RUN", type, token, "NO_SESSION");
    AutogearRequesterState* const state = GetAutogearRequesterState(requester);
    if (!state)
        return SendProtocolError(requester, replyType, "RUN", type, token, "BUSY");
    if (type == "AUTOGEAR_APPLY")
    {
        ApplyPreparedAutogear(requester, replyType, *state, token);
        return true;
    }
    auto const now = std::chrono::steady_clock::now();
    if (now - state->readStart >= std::chrono::seconds(2))
    {
        state->readStart = now;
        state->reads = 0;
    }
    if (++state->reads > 64)
        return SendProtocolError(requester, replyType, "RUN", type, token, "RATE_LIMIT");
    std::string name;
    if (!TryUrlDecodeField(fields[2], name, kMaxBotNameLength, false) || name != Trim(name))
        return SendProtocolError(requester, replyType, "RUN", type, token, "BAD_TARGET");
    Player* bot = nullptr;
    uint32 qualityCap = 0, ilvlCap = 0;
    std::string reason;
    char const* const response = type == "AUTOGEAR_INFO" ? "AUTOGEAR_INFO" : "AUTOGEAR_READY";
    int const resetField = type == "AUTOGEAR_INFO" ? -1 : 0;
    if (!ResolveAutogearTarget(requester, name, bot, qualityCap, ilvlCap, reason))
    {
        SendAutogearReply(requester, replyType, response, token, false, reason, 0, 0, resetField);
        return true;
    }
    if (type == "AUTOGEAR_INFO")
    {
        SendAutogearReply(requester, replyType, response, token, true, "READY", qualityCap, ilvlCap);
        return true;
    }
    uint32 value = 0;
    if (fields[4].size() > 5 || !TryParseUint32Field(fields[4], 0, 99999, value))
        return SendProtocolError(requester, replyType, "RUN", type, token, "BAD_ARGUMENT");
    if (fields[5] != "0" && fields[5] != "1")
        return SendProtocolError(requester, replyType, "RUN", type, token, "BAD_RESET");
    for (AutogearResult const& result : state->results)
        if (result.token == token)
            return SendProtocolError(requester, replyType, "RUN", type, token, "TOKEN_USED");
    if (state->plan.token == token)
        return SendProtocolError(requester, replyType, "RUN", type, token, "TOKEN_USED");
    AutogearPlan plan;
    if (!ResolveAutogearOptions(requester, fields[3], value, qualityCap, ilvlCap, plan.quality, plan.ilvl, reason))
    {
        SendAutogearReply(requester, replyType, response, token, false, reason, 0, 0, 0);
        return true;
    }
    plan.token = token;
    plan.botName = bot->GetName();
    plan.botGuid = bot->GetGUID().GetCounter();
    plan.mode = fields[3];
    plan.value = value;
    plan.qualityCap = qualityCap;
    plan.ilvlCap = ilvlCap;
    plan.reset = fields[5] == "1";
    plan.secondChance = PLAYERBOT_CONFIG(TwoRoundsGearInit, twoRoundsGearInit);
    plan.requesterMap = requester->GetMapId();
    plan.botMap = bot->GetMapId();
    plan.worn = AutogearWornSnapshot(bot);
    plan.created = now;
    state->plan = plan;
    SendAutogearReply(requester, replyType, response, token, true, "READY", plan.quality, plan.ilvl, plan.reset ? 1 : 0);
    return true;
}
// MB_AUTOGEAR_OPTIONS_V1_END

// MB_SPELLBOOK_CAST_V1_BEGIN
struct SpellbookCastRequestState
{
    std::deque<std::chrono::steady_clock::time_point> requests;
    std::deque<std::pair<std::string, std::chrono::steady_clock::time_point>> recentTokens;
};

std::unordered_map<uint64, SpellbookCastRequestState> gSpellbookCastRequestStates;

void PruneSpellbookCastRequestState(
    SpellbookCastRequestState& state,
    std::chrono::steady_clock::time_point const now)
{
    while (!state.requests.empty() && now - state.requests.front() >= kSpellbookCastRateWindow)
        state.requests.pop_front();

    while (!state.recentTokens.empty() && now - state.recentTokens.front().second >= kSpellbookCastReplayTtl)
        state.recentTokens.pop_front();

    while (state.recentTokens.size() > kSpellbookCastMaxRecentTokens)
        state.recentTokens.pop_front();
}

SpellbookCastRequestState* GetSpellbookCastRequestState(Player* requester)
{
    if (!requester)
        return nullptr;

    auto const now = std::chrono::steady_clock::now();
    uint64 const key = requester->GetGUID().GetCounter();
    auto stateIt = gSpellbookCastRequestStates.find(key);

    if (stateIt == gSpellbookCastRequestStates.end())
    {
        if (gSpellbookCastRequestStates.size() >= kSpellbookCastMaxRequesterStates)
        {
            for (auto it = gSpellbookCastRequestStates.begin(); it != gSpellbookCastRequestStates.end();)
            {
                PruneSpellbookCastRequestState(it->second, now);
                if (it->second.requests.empty() && it->second.recentTokens.empty())
                    it = gSpellbookCastRequestStates.erase(it);
                else
                    ++it;
            }
        }

        if (gSpellbookCastRequestStates.size() >= kSpellbookCastMaxRequesterStates)
            return nullptr;

        stateIt = gSpellbookCastRequestStates.emplace(key, SpellbookCastRequestState{}).first;
    }

    PruneSpellbookCastRequestState(stateIt->second, now);
    return &stateIt->second;
}

bool ConsumeSpellbookCastRateLimit(Player* requester)
{
    SpellbookCastRequestState* const state = GetSpellbookCastRequestState(requester);
    if (!state)
        return false;

    if (state->requests.size() >= kSpellbookCastRateLimit)
        return false;

    state->requests.push_back(std::chrono::steady_clock::now());
    return true;
}

bool RegisterSpellbookCastToken(Player* requester, std::string const& token)
{
    SpellbookCastRequestState* const state = GetSpellbookCastRequestState(requester);
    if (!state)
        return false;

    for (auto const& entry : state->recentTokens)
        if (entry.first == token)
            return false;

    state->recentTokens.emplace_back(token, std::chrono::steady_clock::now());
    while (state->recentTokens.size() > kSpellbookCastMaxRecentTokens)
        state->recentTokens.pop_front();
    return true;
}

bool IsSpellbookCastSpell(Player* bot, uint32 spellId)
{
    if (!bot || !spellId)
        return false;

    std::vector<SpellbookEntryData> const entries = BuildSpellbookEntries(bot);
    for (SpellbookEntryData const& entry : entries)
        if (entry.spellId == spellId)
            return true;

    return false;
}

void SendSpellbookCastAck(
    Player* requester,
    ChatMsg replyType,
    std::string const& token,
    uint32 spellId,
    bool ok,
    std::string const& targetName,
    std::string const& reason)
{
    if (!requester)
        return;

    std::ostringstream payload;
    payload << token
        << kFieldSeparator << spellId
        << kFieldSeparator << (ok ? "OK" : "ERR")
        << kFieldSeparator << UrlEncodeField(targetName)
        << kFieldSeparator << UrlEncodeField(reason);

    std::string payloadText = payload.str();
    if (!IsAddonPacketWithinBudget("SPELLBOOK_CAST_ACK", payloadText))
    {
        std::ostringstream compact;
        compact << token
            << kFieldSeparator << spellId
            << kFieldSeparator << (ok ? "OK" : "ERR")
            << kFieldSeparator
            << kFieldSeparator << UrlEncodeField(reason);
        payloadText = compact.str();
    }

    SendAddonPacket(requester, replyType, "SPELLBOOK_CAST_ACK", payloadText);
}

std::string DiagnoseSpellbookCastFailure(Player* bot, SpellInfo const* spellInfo, Unit* target)
{
    if (!bot || !spellInfo || !target)
        return "CANNOT_CAST";

    Spell spell(bot, spellInfo, TRIGGERED_NONE);
    SpellCastTargets targets;
    targets.SetUnitTarget(target);
    spell.InitExplicitTargets(targets);

    std::string const reason = GetSpellCastFailureReason(spell.CheckCast(true));
    return reason == "OK" ? "CANNOT_CAST" : reason;
}

bool ApplySpellbookCast(
    Player* requester,
    Player* bot,
    PlayerbotAI* botAI,
    uint32 spellId,
    std::string& targetName,
    std::string& reason)
{
    targetName.clear();
    reason = "BAD_REQUEST";

    if (!requester || !bot || !botAI || !spellId)
        return false;

    if (!IsSpellbookCastSpell(bot, spellId))
    {
        reason = "SPELL_NOT_ALLOWED";
        return false;
    }

    SpellInfo const* const spellInfo = sSpellMgr->GetSpellInfo(spellId);
    if (!spellInfo || spellInfo->IsPassive())
    {
        reason = "BAD_SPELL";
        return false;
    }

    if ((spellInfo->Targets & TARGET_FLAG_ITEM) ||
        (spellInfo->Targets & TARGET_FLAG_GAMEOBJECT_ITEM) ||
        spellInfo->Effects[0].Effect == SPELL_EFFECT_OPEN_LOCK ||
        spellInfo->Effects[0].Effect == SPELL_EFFECT_SKINNING)
    {
        reason = "UNSUPPORTED_TARGET";
        return false;
    }

    if (bot->GetTradeData())
    {
        reason = "TRADE_ACTIVE";
        return false;
    }

    if (Pet* const pet = bot->GetPet())
    {
        if (pet->HasSpell(spellId))
        {
            reason = "PET_SPELL_NOT_ALLOWED";
            return false;
        }
    }

    if (bot->HasUnitState(UNIT_STATE_LOST_CONTROL))
    {
        reason = "LOST_CONTROL";
        return false;
    }

    if ((bot->IsFlying() && !bot->HasAura(kSpellbookCastGravityLapseTk) && !bot->HasAura(kSpellbookCastGravityLapseMgt)) ||
        bot->HasUnitState(UNIT_STATE_IN_FLIGHT))
    {
        reason = "IN_FLIGHT";
        return false;
    }

    if (bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL) != nullptr)
    {
        reason = "CHANNELING";
        return false;
    }

    if (bot->GetSpellHistory()->HasCooldown(spellId, 0, true))
    {
        reason = "NOT_READY";
        return false;
    }

    uint32 const castTime = !spellInfo->IsChanneled() ? spellInfo->CalcCastTime(bot) : spellInfo->GetDuration();
    if ((castTime || spellInfo->IsAutoRepeatRangedSpell()) && bot->isMoving())
    {
        reason = "MOVING";
        return false;
    }

    Unit* target = nullptr;
    if (requester->GetTarget())
        target = botAI->GetUnit(requester->GetTarget());
    if (!target || !target->IsInWorld())
        target = bot;

    targetName = target->GetName();

    if (!botAI->CanCastSpell(spellId, target, true))
    {
        reason = DiagnoseSpellbookCastFailure(bot, spellInfo, target);
        return false;
    }

    bool const debugSpellWasEnabled = botAI->HasStrategy("debug spell", BOT_STATE_NON_COMBAT);
    if (debugSpellWasEnabled)
        botAI->ChangeStrategy("-debug spell", BOT_STATE_NON_COMBAT);

    bool const castStarted = botAI->CastSpell(spellId, target);

    if (debugSpellWasEnabled && !botAI->HasStrategy("debug spell", BOT_STATE_NON_COMBAT))
        botAI->ChangeStrategy("+debug spell", BOT_STATE_NON_COMBAT);

    reason = castStarted ? "OK" : DiagnoseSpellbookCastFailure(bot, spellInfo, target);
    return castStarted;
}

void RunSpellbookCastCommand(
    Player* requester,
    ChatMsg replyType,
    std::string const& botNameValue,
    std::string const& requestToken,
    uint32 spellId)
{
    std::string const botName = Trim(botNameValue);
    std::string const token = Trim(requestToken);
    Player* const bot = requester ? FindBotByName(requester, botName) : nullptr;
    PlayerbotAI* const botAI = bot ? GetBotAI(bot) : nullptr;
    bool ok = false;
    std::string targetName;
    std::string reason = "BAD_REQUEST";

    if (!requester || !requester->GetSession())
        reason = "NO_SESSION";
    else if (!ConsumeSpellbookCastRateLimit(requester))
        reason = "RATE_LIMIT";
    else if (!RegisterSpellbookCastToken(requester, token))
        reason = "REPLAY";
    else if (!bot)
        reason = "NO_BOT";
    else if (bot == requester)
        reason = "SELF_NOT_ALLOWED";
    else if (!bot->GetSession() || !bot->IsInWorld())
        reason = "BOT_UNAVAILABLE";
    else if (!botAI)
        reason = "NO_AI";
    else if (!botAI->GetSecurity() ||
             !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
        reason = "FORBIDDEN";
    else
        ok = ApplySpellbookCast(requester, bot, botAI, spellId, targetName, reason);

    SendSpellbookCastAck(requester, replyType, token, spellId, ok, targetName, reason);
}
// MB_SPELLBOOK_CAST_V1_END
// MB_SPELLBOOK_IGNORE_V1_BEGIN
struct SpellbookIgnoreRequestState
{
    std::deque<std::chrono::steady_clock::time_point> requests;
    std::deque<std::pair<std::string, std::chrono::steady_clock::time_point>> recentTokens;
};

std::unordered_map<uint64, SpellbookIgnoreRequestState> gSpellbookIgnoreRequestStates;

void PruneSpellbookIgnoreRequestState(
    SpellbookIgnoreRequestState& state,
    std::chrono::steady_clock::time_point const now)
{
    while (!state.requests.empty() && now - state.requests.front() >= kSpellbookIgnoreRateWindow)
        state.requests.pop_front();

    while (!state.recentTokens.empty() && now - state.recentTokens.front().second >= kSpellbookIgnoreReplayTtl)
        state.recentTokens.pop_front();

    while (state.recentTokens.size() > kSpellbookIgnoreMaxRecentTokens)
        state.recentTokens.pop_front();
}

SpellbookIgnoreRequestState* GetSpellbookIgnoreRequestState(Player* requester)
{
    if (!requester)
        return nullptr;

    auto const now = std::chrono::steady_clock::now();
    uint64 const key = requester->GetGUID().GetCounter();
    auto stateIt = gSpellbookIgnoreRequestStates.find(key);

    if (stateIt == gSpellbookIgnoreRequestStates.end())
    {
        if (gSpellbookIgnoreRequestStates.size() >= kSpellbookIgnoreMaxRequesterStates)
        {
            for (auto it = gSpellbookIgnoreRequestStates.begin(); it != gSpellbookIgnoreRequestStates.end();)
            {
                PruneSpellbookIgnoreRequestState(it->second, now);
                if (it->second.requests.empty() && it->second.recentTokens.empty())
                    it = gSpellbookIgnoreRequestStates.erase(it);
                else
                    ++it;
            }
        }

        if (gSpellbookIgnoreRequestStates.size() >= kSpellbookIgnoreMaxRequesterStates)
            return nullptr;

        stateIt = gSpellbookIgnoreRequestStates.emplace(key, SpellbookIgnoreRequestState{}).first;
    }

    PruneSpellbookIgnoreRequestState(stateIt->second, now);
    return &stateIt->second;
}

bool ConsumeSpellbookIgnoreRateLimit(Player* requester)
{
    SpellbookIgnoreRequestState* const state = GetSpellbookIgnoreRequestState(requester);
    if (!state)
        return false;

    if (state->requests.size() >= kSpellbookIgnoreRateLimit)
        return false;

    state->requests.push_back(std::chrono::steady_clock::now());
    return true;
}

bool RegisterSpellbookIgnoreToken(Player* requester, std::string const& token)
{
    SpellbookIgnoreRequestState* const state = GetSpellbookIgnoreRequestState(requester);
    if (!state)
        return false;

    for (auto const& entry : state->recentTokens)
        if (entry.first == token)
            return false;

    state->recentTokens.emplace_back(token, std::chrono::steady_clock::now());
    while (state->recentTokens.size() > kSpellbookIgnoreMaxRecentTokens)
        state->recentTokens.pop_front();
    return true;
}

void SendSpellbookIgnoreAck(
    Player* requester,
    ChatMsg replyType,
    std::string const& token,
    uint32 spellId,
    std::string const& action,
    bool ok,
    bool ignored,
    std::string const& reason)
{
    if (!requester)
        return;

    std::ostringstream payload;
    payload << token
        << kFieldSeparator << spellId
        << kFieldSeparator << action
        << kFieldSeparator << (ok ? "OK" : "ERR")
        << kFieldSeparator << (ignored ? 1 : 0)
        << kFieldSeparator << UrlEncodeField(reason);

    SendAddonPacket(requester, replyType, "SPELLBOOK_IGNORE_ACK", payload.str());
}

void RunSpellbookIgnoreCommand(
    Player* requester,
    ChatMsg replyType,
    std::string const& botNameValue,
    std::string const& requestToken,
    uint32 spellId,
    std::string const& actionValue)
{
    std::string const botName = Trim(botNameValue);
    std::string const token = Trim(requestToken);
    std::string const action = Trim(actionValue);
    Player* const bot = requester ? FindBotByName(requester, botName) : nullptr;
    PlayerbotAI* const botAI = bot ? GetBotAI(bot) : nullptr;
    bool ok = false;
    bool ignored = false;
    std::string reason = "BAD_REQUEST";

    if (!requester || !requester->GetSession())
        reason = "NO_SESSION";
    else if (!ConsumeSpellbookIgnoreRateLimit(requester))
        reason = "RATE_LIMIT";
    else if (!RegisterSpellbookIgnoreToken(requester, token))
        reason = "REPLAY";
    else if (!bot)
        reason = "NO_BOT";
    else if (bot == requester)
        reason = "SELF_NOT_ALLOWED";
    else if (!bot->GetSession() || !bot->IsInWorld())
        reason = "BOT_UNAVAILABLE";
    else if (!botAI)
        reason = "NO_AI";
    else if (!botAI->GetSecurity() ||
             !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
        reason = "FORBIDDEN";
    else if (!IsSpellbookCastSpell(bot, spellId))
        reason = "SPELL_NOT_ALLOWED";
    else if (action != "IGNORE" && action != "ALLOW")
        reason = "BAD_REQUEST";
    else
    {
        AiObjectContext* const context = botAI->GetAiObjectContext();
        if (!context)
            reason = "NO_CONTEXT";
        else
        {
            std::set<uint32>& skipSpells =
                context->GetValue<std::set<uint32>&>("skip spells list")->Get();

            bool const wantIgnored = action == "IGNORE";
            bool const wasIgnored = IsSpellbookChainIgnored(skipSpells, spellId);

            if (wantIgnored != wasIgnored)
            {
                if (wantIgnored)
                    skipSpells.insert(spellId);
                else
                    AllowSpellbookChain(skipSpells, spellId);

                PlayerbotRepository::instance().Save(botAI);
            }

            ignored = IsSpellbookChainIgnored(skipSpells, spellId);
            ok = ignored == wantIgnored;
            reason = ok ? "OK" : "FAILED";
        }
    }

    SendSpellbookIgnoreAck(requester, replyType, token, spellId, action, ok, ignored, reason);
}
// MB_SPELLBOOK_IGNORE_V1_END

// MB_BOT_MAINTENANCE_V1_BEGIN
struct BotMaintenanceRequestState
{
    std::deque<std::chrono::steady_clock::time_point> requests;
    std::deque<std::pair<std::string, std::chrono::steady_clock::time_point>> recentTokens;
};

std::map<uint64, BotMaintenanceRequestState> gBotMaintenanceRequestStates;

void PruneBotMaintenanceRequestState(
    BotMaintenanceRequestState& state,
    std::chrono::steady_clock::time_point const now)
{
    while (!state.requests.empty() && now - state.requests.front() >= kBotMaintenanceRateWindow)
        state.requests.pop_front();

    while (!state.recentTokens.empty() && now - state.recentTokens.front().second >= kBotMaintenanceReplayTtl)
        state.recentTokens.pop_front();

    while (state.recentTokens.size() > kBotMaintenanceMaxRecentTokens)
        state.recentTokens.pop_front();
}

BotMaintenanceRequestState* GetBotMaintenanceRequestState(Player* requester)
{
    if (!requester)
        return nullptr;

    auto const now = std::chrono::steady_clock::now();
    uint64 const key = requester->GetGUID().GetCounter();
    auto stateIt = gBotMaintenanceRequestStates.find(key);

    if (stateIt == gBotMaintenanceRequestStates.end())
    {
        if (gBotMaintenanceRequestStates.size() >= kBotMaintenanceMaxRequesterStates)
        {
            for (auto it = gBotMaintenanceRequestStates.begin(); it != gBotMaintenanceRequestStates.end();)
            {
                PruneBotMaintenanceRequestState(it->second, now);
                if (it->second.requests.empty() && it->second.recentTokens.empty())
                    it = gBotMaintenanceRequestStates.erase(it);
                else
                    ++it;
            }
        }

        if (gBotMaintenanceRequestStates.size() >= kBotMaintenanceMaxRequesterStates)
            return nullptr;

        stateIt = gBotMaintenanceRequestStates.emplace(key, BotMaintenanceRequestState{}).first;
    }

    PruneBotMaintenanceRequestState(stateIt->second, now);
    return &stateIt->second;
}

bool ConsumeBotMaintenanceRateLimit(Player* requester)
{
    BotMaintenanceRequestState* const state = GetBotMaintenanceRequestState(requester);
    if (!state)
        return false;

    if (state->requests.size() >= kBotMaintenanceRateLimit)
        return false;

    state->requests.push_back(std::chrono::steady_clock::now());
    return true;
}

bool RegisterBotMaintenanceToken(Player* requester, std::string const& token)
{
    BotMaintenanceRequestState* const state = GetBotMaintenanceRequestState(requester);
    if (!state)
        return false;

    for (auto const& entry : state->recentTokens)
        if (entry.first == token)
            return false;

    state->recentTokens.emplace_back(token, std::chrono::steady_clock::now());
    while (state->recentTokens.size() > kBotMaintenanceMaxRecentTokens)
        state->recentTokens.pop_front();
    return true;
}

bool ApplyMaintenanceToBot(Player* bot, PlayerbotAI* botAI, std::string& reason)
{
    if (!bot || !botAI)
    {
        reason = "NO_AI";
        return false;
    }

    if (!PLAYERBOT_CONFIG(MaintenanceCommand, maintenanceCommand))
    {
        reason = "DISABLED";
        return false;
    }

    PlayerbotFactory factory(bot, bot->GetLevel());

    if (!botAI->IsAltBot())
    {
        factory.InitAttunementQuests();
        factory.InitBags(false);
        factory.InitAmmo();
        factory.InitFood();
        factory.InitConsumables();
        factory.InitPotions();
        factory.InitTalentsTree(true);
        factory.InitPet();
        factory.InitPetTalents();
        factory.InitSkills();
        factory.InitClassSpells();
        factory.InitAvailableSpells();
        factory.InitReputation();
        factory.InitSpecialSpells();
        factory.InitMounts();
        factory.InitGlyphs(false);
        factory.InitReagents();
        factory.InitKeyring();
        if (bot->GetLevel() >= PLAYERBOT_CONFIG(MinEnchantingBotLevel, minEnchantingBotLevel))
            factory.ApplyEnchantAndGemsNew();
    }
    else
    {
        if (PLAYERBOT_CONFIG(AltMaintenanceAttunementQs, altMaintenanceAttunementQs))
            factory.InitAttunementQuests();
        if (PLAYERBOT_CONFIG(AltMaintenanceBags, altMaintenanceBags))
            factory.InitBags(false);
        if (PLAYERBOT_CONFIG(AltMaintenanceAmmo, altMaintenanceAmmo))
            factory.InitAmmo();
        if (PLAYERBOT_CONFIG(AltMaintenanceFood, altMaintenanceFood))
            factory.InitFood();
        if (PLAYERBOT_CONFIG(AltMaintenanceConsumables, altMaintenanceConsumables))
            factory.InitConsumables();
        if (PLAYERBOT_CONFIG(AltMaintenancePotions, altMaintenancePotions))
            factory.InitPotions();
        if (PLAYERBOT_CONFIG(AltMaintenanceTalentTree, altMaintenanceTalentTree))
            factory.InitTalentsTree(true);
        if (PLAYERBOT_CONFIG(AltMaintenancePet, altMaintenancePet))
            factory.InitPet();
        if (PLAYERBOT_CONFIG(AltMaintenancePetTalents, altMaintenancePetTalents))
            factory.InitPetTalents();
        if (PLAYERBOT_CONFIG(AltMaintenanceSkills, altMaintenanceSkills))
            factory.InitSkills();
        if (PLAYERBOT_CONFIG(AltMaintenanceClassSpells, altMaintenanceClassSpells))
            factory.InitClassSpells();
        if (PLAYERBOT_CONFIG(AltMaintenanceAvailableSpells, altMaintenanceAvailableSpells))
            factory.InitAvailableSpells();
        if (PLAYERBOT_CONFIG(AltMaintenanceReputation, altMaintenanceReputation))
            factory.InitReputation();
        if (PLAYERBOT_CONFIG(AltMaintenanceSpecialSpells, altMaintenanceSpecialSpells))
            factory.InitSpecialSpells();
        if (PLAYERBOT_CONFIG(AltMaintenanceMounts, altMaintenanceMounts))
            factory.InitMounts();
        if (PLAYERBOT_CONFIG(AltMaintenanceGlyphs, altMaintenanceGlyphs))
            factory.InitGlyphs(false);
        if (PLAYERBOT_CONFIG(AltMaintenanceReagents, altMaintenanceReagents))
            factory.InitReagents();
        if (PLAYERBOT_CONFIG(AltMaintenanceKeyring, altMaintenanceKeyring))
            factory.InitKeyring();
        if (PLAYERBOT_CONFIG(AltMaintenanceGemsEnchants, altMaintenanceGemsEnchants) &&
            bot->GetLevel() >= PLAYERBOT_CONFIG(MinEnchantingBotLevel, minEnchantingBotLevel))
            factory.ApplyEnchantAndGemsNew();
    }

    bot->DurabilityRepairAll(false, 1.0f, false);
    bot->SendTalentsInfoData(false);
    reason = "APPLIED";
    return true;
}

void SendBotMaintenanceAck(
    Player* requester,
    ChatMsg replyType,
    std::string const& token,
    std::string const& botName,
    bool ok,
    std::string const& reason)
{
    if (!requester)
        return;

    std::ostringstream payload;
    payload << token
        << kFieldSeparator << UrlEncodeField(botName)
        << kFieldSeparator << (ok ? "OK" : "ERR")
        << kFieldSeparator << UrlEncodeField(reason);
    SendAddonPacket(requester, replyType, "BOT_MAINTENANCE_ACK", payload.str());
}

void RunBotMaintenanceCommand(
    Player* requester,
    ChatMsg replyType,
    std::string const& botNameValue,
    std::string const& requestToken)
{
    std::string const botName = Trim(botNameValue);
    std::string const token = Trim(requestToken);
    Player* const bot = requester ? FindBotByName(requester, botName) : nullptr;
    std::string const effectiveBotName = bot ? bot->GetName() : botName;
    PlayerbotAI* const botAI = bot ? GetBotAI(bot) : nullptr;
    bool ok = false;
    std::string reason = "BAD_REQUEST";

    if (!requester || !requester->GetSession())
        reason = "NO_SESSION";
    else if (!ConsumeBotMaintenanceRateLimit(requester))
        reason = "RATE_LIMIT";
    else if (!RegisterBotMaintenanceToken(requester, token))
        reason = "REPLAY";
    else if (!bot)
        reason = "NO_BOT";
    else if (bot == requester)
        reason = "SELF_NOT_ALLOWED";
    else if (!bot->GetSession() || !bot->IsInWorld())
        reason = "BOT_UNAVAILABLE";
    else if (!botAI)
        reason = "NO_AI";
    else if (!botAI->GetSecurity() ||
             !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
        reason = "FORBIDDEN";
    else
        ok = ApplyMaintenanceToBot(bot, botAI, reason);

    SendBotMaintenanceAck(requester, replyType, token, effectiveBotName, ok, reason);
}
// MB_BOT_MAINTENANCE_V1_END

// MB_BOT_WIPE_V1_BEGIN
struct BotWipeRequestState
{
    std::deque<std::chrono::steady_clock::time_point> requests;
    std::deque<std::pair<std::string, std::chrono::steady_clock::time_point>> recentTokens;
};

std::map<uint64, BotWipeRequestState> gBotWipeRequestStates;

void PruneBotWipeRequestState(
    BotWipeRequestState& state,
    std::chrono::steady_clock::time_point const now)
{
    while (!state.requests.empty() && now - state.requests.front() >= kBotWipeRateWindow)
        state.requests.pop_front();

    while (!state.recentTokens.empty() && now - state.recentTokens.front().second >= kBotWipeReplayTtl)
        state.recentTokens.pop_front();

    while (state.recentTokens.size() > kBotWipeMaxRecentTokens)
        state.recentTokens.pop_front();
}

BotWipeRequestState* GetBotWipeRequestState(Player* requester)
{
    if (!requester)
        return nullptr;

    auto const now = std::chrono::steady_clock::now();
    uint64 const key = requester->GetGUID().GetCounter();
    auto stateIt = gBotWipeRequestStates.find(key);

    if (stateIt == gBotWipeRequestStates.end())
    {
        if (gBotWipeRequestStates.size() >= kBotWipeMaxRequesterStates)
        {
            for (auto it = gBotWipeRequestStates.begin(); it != gBotWipeRequestStates.end();)
            {
                PruneBotWipeRequestState(it->second, now);
                if (it->second.requests.empty() && it->second.recentTokens.empty())
                    it = gBotWipeRequestStates.erase(it);
                else
                    ++it;
            }
        }

        if (gBotWipeRequestStates.size() >= kBotWipeMaxRequesterStates)
            return nullptr;

        stateIt = gBotWipeRequestStates.emplace(key, BotWipeRequestState{}).first;
    }

    PruneBotWipeRequestState(stateIt->second, now);
    return &stateIt->second;
}

bool ConsumeBotWipeRateLimit(Player* requester)
{
    BotWipeRequestState* const state = GetBotWipeRequestState(requester);
    if (!state)
        return false;

    if (state->requests.size() >= kBotWipeRateLimit)
        return false;

    state->requests.push_back(std::chrono::steady_clock::now());
    return true;
}

bool RegisterBotWipeToken(Player* requester, std::string const& token)
{
    BotWipeRequestState* const state = GetBotWipeRequestState(requester);
    if (!state)
        return false;

    for (auto const& entry : state->recentTokens)
        if (entry.first == token)
            return false;

    state->recentTokens.emplace_back(token, std::chrono::steady_clock::now());
    while (state->recentTokens.size() > kBotWipeMaxRecentTokens)
        state->recentTokens.pop_front();
    return true;
}

void SendBotWipeAck(
    Player* requester,
    ChatMsg replyType,
    std::string const& token,
    std::string const& botName,
    bool ok,
    std::string const& reason)
{
    if (!requester)
        return;

    std::ostringstream payload;
    payload << token
        << kFieldSeparator << UrlEncodeField(botName)
        << kFieldSeparator << (ok ? "OK" : "ERR")
        << kFieldSeparator << UrlEncodeField(reason);
    SendAddonPacket(requester, replyType, "BOT_WIPE_ACK", payload.str());
}

void RunBotWipeCommand(
    Player* requester,
    ChatMsg replyType,
    std::string const& botNameValue,
    std::string const& requestToken)
{
    std::string const botName = Trim(botNameValue);
    std::string const token = Trim(requestToken);
    Player* const bot = requester ? FindBotByName(requester, botName) : nullptr;
    std::string const effectiveBotName = bot ? bot->GetName() : botName;
    PlayerbotAI* const botAI = bot ? GetBotAI(bot) : nullptr;
    bool ok = false;
    std::string reason = "BAD_REQUEST";

    if (!requester || !requester->GetSession() || !requester->IsInWorld())
        reason = "NO_SESSION";
    else if (!ConsumeBotWipeRateLimit(requester))
        reason = "RATE_LIMIT";
    else if (!RegisterBotWipeToken(requester, token))
        reason = "REPLAY";
    else if (!bot)
        reason = "NO_BOT";
    else if (bot == requester)
        reason = "SELF_NOT_ALLOWED";
    else if (!bot->GetSession() || !bot->IsInWorld())
        reason = "BOT_UNAVAILABLE";
    else if (!botAI)
        reason = "NO_AI";
    else if (!IsBotMasteredByRequester(requester, bot))
        reason = "NOT_MASTER";
    else if (!botAI->GetSecurity() ||
             !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
        reason = "FORBIDDEN";
    else if (!bot->IsAlive())
        reason = "ALREADY_DEAD";
    else
    {
        bot->Kill(bot, bot);
        ok = !bot->IsAlive();
        reason = ok ? "OK" : "FAILED";
    }

    SendBotWipeAck(requester, replyType, token, effectiveBotName, ok, reason);
}
// MB_BOT_WIPE_V1_END

void RunSelfActionCommand(
    Player* requester,
    ChatMsg replyType,
    std::string const& requestToken,
    std::string const& actionValue,
    std::string const& argumentValue)
{
    std::string const token = Trim(requestToken);
    std::string const action = ToUpper(Trim(actionValue));
    std::string const argument = Trim(argumentValue);
    bool ok = false;
    std::string reason = "BAD_REQUEST";

    if (!requester || !requester->GetSession())
        reason = "NO_SESSION";
    else if (!IsSelfBot(requester))
        reason = "NOT_SELF_BOT";
    else if (!ConsumeSelfBotRequestRateLimit(requester))
        reason = "RATE_LIMIT";
    else if ((action == "AUTOGEAR" || action == "MAINTENANCE") &&
             !ConsumeSelfBotHeavyActionRateLimit(requester))
        reason = "RATE_LIMIT";
    else
    {
        PlayerbotAI* const botAI = GetBotAI(requester);
        if (!botAI)
            reason = "NO_AI";
        else if (!botAI->GetSecurity() ||
                 !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
            reason = "FORBIDDEN";
        else if (action == "WAIT_ATTACK_TIME")
        {
            if (argument != "0" && argument != "3" && argument != "5" && argument != "10")
                reason = "BAD_ARGUMENT";
            else if (!botAI->GetAiObjectContext())
                reason = "NO_CONTEXT";
            else
            {
                uint8 const value = static_cast<uint8>(std::strtoul(argument.c_str(), nullptr, 10));
                botAI->GetAiObjectContext()->GetValue<uint8>("wait for attack time")->Set(value);
                ok = true;
                reason = "APPLIED";
            }
        }
        else if (action == "AUTOGEAR")
        {
            if (!argument.empty())
                reason = "BAD_ARGUMENT";
            else if (!PLAYERBOT_CONFIG(AutoGearCommand, autoGearCommand))
                reason = "DISABLED";
            else if (!PLAYERBOT_CONFIG(AutoGearCommandAltBots, autoGearCommandAltBots) &&
                     !sPlayerbotAIConfig.IsInRandomAccountList(requester->GetSession()->GetAccountId()))
                reason = "ALT_BOT_REFUSED";
            else
            {
                uint32 const quality = static_cast<uint32>(PLAYERBOT_CONFIG(AutoGearQualityLimit, autoGearQualityLimit));
                uint32 const ilvl = static_cast<uint32>(PLAYERBOT_CONFIG(AutoGearScoreLimit, autoGearScoreLimit));
                PlayerbotFactory::AutoGear(requester, quality, ilvl, true);
                ok = true;
                reason = "APPLIED";
            }
        }
        else if (action == "MAINTENANCE")
        {
            if (!argument.empty())
                reason = "BAD_ARGUMENT";
            else
                ok = ApplyMaintenanceToBot(requester, botAI, reason);
        }
        else
            reason = "UNSUPPORTED_ACTION";
    }

    SendSelfActionAck(requester, replyType, token, action, ok, reason);
}
void RunSelfStrategyMutationCommand(
    Player* requester,
    ChatMsg replyType,
    std::string const& requestToken,
    std::string const& stateScopeValue,
    std::string const& encodedChanges)
{
    std::string const token = Trim(requestToken);
    std::string const stateScope = ToUpper(Trim(stateScopeValue));
    std::string status = "ERR";
    std::string reason = "UNKNOWN";

    if (!requester || !requester->GetSession())
        reason = "NO_SESSION";
    else if (stateScope != "C" && stateScope != "N")
        reason = "BAD_STATE";
    else
    {
        std::string rawChanges;
        if (!TryUrlDecodeField(encodedChanges, rawChanges, kMaxCommandLength, false))
            reason = "BAD_ENCODING";
        else
        {
            std::string normalizedChanges;
            std::vector<StrategyMutationOperation> operations;
            if (!TryNormalizeStrategyChanges(rawChanges, normalizedChanges, operations, reason))
            {
                // reason already set by the shared strict normalizer.
            }
            else
            {
                BotState const botState = stateScope == "C" ? BOT_STATE_COMBAT : BOT_STATE_NON_COMBAT;
                std::string const actionName = stateScope == "C" ? "co" : "nc";

                if (!IsAllowedSelfStrategyFoundationMutation(requester, botState, operations, reason))
                {
                    // SelfBot mutations remain restricted by the state- and class-aware server allowlist.
                }
                else if (!ConsumeStrategyMutationRateLimit(requester))
                    reason = "RATE_LIMIT";
                else if (!IsSelfBot(requester))
                    reason = "NOT_SELF_BOT";
                else if (!GET_PLAYERBOT_AI(requester))
                    reason = "NO_AI";
                else
                {
                    std::string deferredFailureReason;
                    DeferredWarlockStoneStartResult const deferredResult =
                        TryBeginDeferredSelfWarlockStoneSwitch(
                            requester,
                            replyType,
                            token,
                            stateScope,
                            normalizedChanges,
                            operations,
                            deferredFailureReason);

                    if (deferredResult == DeferredWarlockStoneStartResult::Started)
                        return;
                    if (deferredResult == DeferredWarlockStoneStartResult::Failed)
                        reason = deferredFailureReason.empty() ? "FAILED" : deferredFailureReason;
                    else if (ApplyNativeStrategyMutation(
                        requester, requester, actionName, botState, normalizedChanges, operations))
                    {
                        status = "OK";
                        reason = "APPLIED";
                    }
                    else
                        reason = "FAILED";
                }
            }
        }
    }

    SendSelfStrategyAck(requester, replyType, token, stateScope, status, reason);
}
bool IsAllowedFormationName(std::string const& formation)
{
    static std::set<std::string> const allowed =
    {
        "arrow",
        "queue",
        "near",
        "melee",
        "line",
        "circle",
        "chaos",
        "shield",
        "far"
    };

    return allowed.find(formation) != allowed.end();
}

// MB_FORMATION_RATE_LIMIT_F4_V1_BEGIN
using FormationQueryRateClock = std::chrono::steady_clock;
std::map<uint32, std::deque<FormationQueryRateClock::time_point>> sFormationQueryRateStates;

bool ConsumeFormationQueryRateLimit(Player* requester)
{
    if (!requester)
        return false;

    FormationQueryRateClock::time_point const now = FormationQueryRateClock::now();
    uint32 const requesterKey = requester->GetGUID().GetCounter();

    auto pruneQueue = [now](std::deque<FormationQueryRateClock::time_point>& requests)
    {
        while (!requests.empty() && now - requests.front() >= kFormationQueryRateWindow)
            requests.pop_front();
    };

    auto stateIt = sFormationQueryRateStates.find(requesterKey);
    if (stateIt == sFormationQueryRateStates.end())
    {
        if (sFormationQueryRateStates.size() >= kFormationQueryMaxRequesterStates)
        {
            for (auto it = sFormationQueryRateStates.begin(); it != sFormationQueryRateStates.end();)
            {
                pruneQueue(it->second);
                if (it->second.empty())
                    it = sFormationQueryRateStates.erase(it);
                else
                    ++it;
            }
        }

        if (sFormationQueryRateStates.size() >= kFormationQueryMaxRequesterStates)
            return false;

        stateIt = sFormationQueryRateStates.emplace(
            requesterKey, std::deque<FormationQueryRateClock::time_point>()).first;
    }

    std::deque<FormationQueryRateClock::time_point>& requests = stateIt->second;
    pruneQueue(requests);
    if (requests.size() >= kFormationQueryRateLimit)
        return false;

    requests.push_back(now);
    return true;
}
// MB_FORMATION_RATE_LIMIT_F4_V1_END

void SendFormationPackets(Player* requester, ChatMsg replyType, std::string const& scopeValue, std::string const& encodedTarget, std::string const& requestToken)
{
    std::string const scope = ToUpper(Trim(scopeValue));
    std::string const target = Trim(UrlDecodeField(encodedTarget));
    std::string const token = Trim(requestToken);

    std::vector<std::pair<std::string, std::string>> entries;

    if (requester && scope == "GROUP" && target.empty() && !token.empty() && token.size() <= 64)
    {
        Group* const requesterGroup = requester->GetGroup();
        if (requesterGroup)
        {
            for (Player* const bot : GetBridgeVisibleBots(requester))
            {
                if (!bot || bot->GetGroup() != requesterGroup)
                    continue;

                std::string formation = "?";

                PlayerbotAI* const botAI = GetBotAI(bot);
                if (botAI && botAI->GetAiObjectContext())
                {
                    AiObjectContext* const context = botAI->GetAiObjectContext();
                    FormationValue* const value = (FormationValue*)context->GetValue<Formation*>("formation");
                    if (value)
                    {
                        formation = Trim(value->Save());
                        if (formation.empty())
                            formation = "?";
                    }
                }

                entries.emplace_back(bot->GetName(), formation);
            }
        }
    }

    std::sort(entries.begin(), entries.end(), [](std::pair<std::string, std::string> const& left, std::pair<std::string, std::string> const& right)
    {
        return left.first < right.first;
    });

    std::ostringstream beginPayload;
    beginPayload << token << kFieldSeparator << entries.size();
    SendAddonPacket(requester, replyType, "FORMATIONS_BEGIN", beginPayload.str());

    uint32 sent = 0;
    for (std::pair<std::string, std::string> const& entry : entries)
    {
        std::ostringstream itemPayload;
        itemPayload << token
            << kFieldSeparator << UrlEncodeField(entry.first)
            << kFieldSeparator << UrlEncodeField(entry.second);

        SendAddonPacket(requester, replyType, "FORMATIONS_ITEM", itemPayload.str());
        ++sent;
    }

    std::ostringstream endPayload;
    endPayload << token << kFieldSeparator << sent;
    SendAddonPacket(requester, replyType, "FORMATIONS_END", endPayload.str());
}

bool ApplyNativeFormation(Player* requester, Player* bot, std::string const& formation)
{
    if (!requester || !bot || !IsAllowedFormationName(formation))
        return false;

    PlayerbotAI* const botAI = GetBotAI(bot);
    if (!botAI || !botAI->GetSecurity() ||
        !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
        return false;

    AiObjectContext* const context = botAI->GetAiObjectContext();
    if (!context)
        return false;

    FormationValue* const value = static_cast<FormationValue*>(context->GetValue<Formation*>("formation"));
    if (!value)
        return false;

    if (value->Save() == formation)
        return true;

    if (!value->Load(formation) || value->Save() != formation)
        return false;

    PlayerbotRepository::instance().Save(botAI);
    return true;
}

void RunFormationCommand(Player* requester, ChatMsg replyType, std::string const& scopeValue, std::string const& encodedTarget, std::string const& requestToken, std::string const& encodedFormation)
{
    std::string const scope = ToUpper(Trim(scopeValue));
    std::string const target = Trim(UrlDecodeField(encodedTarget));
    std::string const token = Trim(requestToken);
    std::string const formation = ToLower(Trim(UrlDecodeField(encodedFormation)));
    uint32 succeeded = 0;
    uint32 failed = 0;

    bool const validRequest =
        requester &&
        scope == "GROUP" &&
        target.empty() &&
        !token.empty() &&
        token.size() <= 64 &&
        formation.size() <= 16 &&
        IsAllowedFormationName(formation);

    if (validRequest && !ConsumeGroupOrderRateLimit(requester))
    {
        SendProtocolError(requester, replyType, "RUN", "FORMATION", token, "RATE_LIMIT");
        return;
    }

    if (validRequest && !RegisterGroupOrderToken(requester, token))
    {
        SendProtocolError(requester, replyType, "RUN", "FORMATION", token, "REPLAY");
        return;
    }

    Group* const requesterGroup = validRequest ? requester->GetGroup() : nullptr;
    if (requesterGroup)
    {
        for (Player* const bot : GetBridgeVisibleBots(requester))
        {
            if (!bot || bot->GetGroup() != requesterGroup)
                continue;

            if (ApplyNativeFormation(requester, bot, formation))
                ++succeeded;
            else
                ++failed;
        }
    }

    std::ostringstream payload;
    payload << scope
        << kFieldSeparator << UrlEncodeField(target)
        << kFieldSeparator << token
        << kFieldSeparator << succeeded
        << kFieldSeparator << failed
        << kFieldSeparator << UrlEncodeField(formation);

    SendAddonPacket(requester, replyType, "FORMATION_ACK", payload.str());
}

// MB_T4B1_GENERIC_RUN_REPLAY_V1_BEGIN
// Protect only the generic RTI/COMBAT/POSITION/LOOT RUN handlers.
// Separate from group-order tokens: those tokens may collide across commands.
std::size_t constexpr kGenericRunRateLimit = 8;
std::chrono::milliseconds constexpr kGenericRunRateWindow(2000);
std::chrono::seconds constexpr kGenericRunReplayTtl(10);
std::size_t constexpr kGenericRunMaxRecentTokens = 64;
std::size_t constexpr kGenericRunMaxRequesterStates = 512;

struct GenericRunGuardState
{
    std::deque<std::chrono::steady_clock::time_point> requests;
    std::deque<std::pair<std::string, std::chrono::steady_clock::time_point>> recentTokens;
};

std::mutex sGenericRunGuardMutex;
std::map<uint32, GenericRunGuardState> sGenericRunGuardStates;

void PruneGenericRunGuardState(GenericRunGuardState& state, std::chrono::steady_clock::time_point now)
{
    while (!state.requests.empty() && now - state.requests.front() >= kGenericRunRateWindow)
        state.requests.pop_front();
    while (!state.recentTokens.empty() && now - state.recentTokens.front().second >= kGenericRunReplayTtl)
        state.recentTokens.pop_front();
}

bool AcceptGenericRunRequest(Player* requester, char const* requestType, std::string const& token, std::string& reason)
{
    if (!requester || !IsValidRequestToken(token))
    {
        reason = "BAD_TOKEN";
        return false;
    }

    std::chrono::steady_clock::time_point const now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> const lock(sGenericRunGuardMutex);
    uint32 const requesterKey = requester->GetGUID().GetCounter();
    auto stateIt = sGenericRunGuardStates.find(requesterKey);

    if (stateIt == sGenericRunGuardStates.end())
    {
        if (sGenericRunGuardStates.size() >= kGenericRunMaxRequesterStates)
        {
            for (auto it = sGenericRunGuardStates.begin(); it != sGenericRunGuardStates.end();)
            {
                PruneGenericRunGuardState(it->second, now);
                if (it->second.requests.empty() && it->second.recentTokens.empty())
                    it = sGenericRunGuardStates.erase(it);
                else
                    ++it;
            }
        }

        if (sGenericRunGuardStates.size() >= kGenericRunMaxRequesterStates)
        {
            reason = "RATE_LIMIT";
            return false;
        }
        stateIt = sGenericRunGuardStates.emplace(requesterKey, GenericRunGuardState{}).first;
    }

    GenericRunGuardState& state = stateIt->second;
    PruneGenericRunGuardState(state, now);
    if (state.requests.size() >= kGenericRunRateLimit)
    {
        reason = "RATE_LIMIT";
        return false;
    }
    state.requests.push_back(now);

    // The key is namespaced by RUN request type; each Addon command owns its counter.
    std::string const scopedToken = std::string(requestType) + ":" + token;
    for (auto const& entry : state.recentTokens)
    {
        if (entry.first == scopedToken)
        {
            reason = "REPLAY";
            return false;
        }
    }

    // Never evict a live token before its TTL expires.
    if (state.recentTokens.size() >= kGenericRunMaxRecentTokens)
    {
        reason = "RATE_LIMIT";
        return false;
    }

    state.recentTokens.push_back({scopedToken, now});
    reason.clear();
    return true;
}
// MB_T4B1_GENERIC_RUN_REPLAY_V1_END

void RunRTICommand(Player* requester, ChatMsg replyType, std::string const& scopeValue, std::string const& encodedTarget, std::string const& requestToken, std::string const& encodedCommand)
{
    std::string const scope = ToUpper(Trim(scopeValue));
    std::string const target = Trim(UrlDecodeField(encodedTarget));
    std::string const token = Trim(requestToken);
    std::string const rawCommand = Trim(UrlDecodeField(encodedCommand));
    std::string const command = NormalizeCombatCommand(rawCommand);
    uint32 executed = 0;

    if (IsAllowedRTICommand(command) && (scope == "ALL" || scope == "GROUP" || scope == "BOT"))
    {
        std::string rejectionReason;
        if (!AcceptGenericRunRequest(requester, "RTI", token, rejectionReason))
        {
            SendProtocolError(requester, replyType, "RUN", "RTI", token, rejectionReason);
            return;
        }

        for (Player* const bot : GetBridgeVisibleBots(requester))
        {
            if (!BotMatchesRTIScope(requester, bot, scope, target))
                continue;

            if (ExecuteSilentBotCommand(requester, bot, command))
                ++executed;
        }
    }

    std::ostringstream payload;
    payload << scope
        << kFieldSeparator << UrlEncodeField(target)
        << kFieldSeparator << token
        << kFieldSeparator << executed
        << kFieldSeparator << UrlEncodeField(command);

    SendAddonPacket(requester, replyType, "RTI_ACK", payload.str());
}

void RunCombatCommand(Player* requester, ChatMsg replyType, std::string const& scopeValue, std::string const& encodedTarget, std::string const& requestToken, std::string const& encodedCommand)
{
    std::string const scope = ToUpper(Trim(scopeValue));
    std::string const target = Trim(UrlDecodeField(encodedTarget));
    std::string const token = Trim(requestToken);
    std::string const rawCommand = Trim(UrlDecodeField(encodedCommand));
    std::string const command = NormalizeCombatCommand(rawCommand);
    uint32 executed = 0;

    if (IsAllowedCombatCommand(command) && (scope == "ALL" || scope == "RAID" || scope == "GROUP" || scope == "PARTY" || scope == "BOT"))
    {
        std::string rejectionReason;
        if (!AcceptGenericRunRequest(requester, "COMBAT", token, rejectionReason))
        {
            SendProtocolError(requester, replyType, "RUN", "COMBAT", token, rejectionReason);
            return;
        }

        for (Player* const bot : GetBridgeVisibleBots(requester))
        {
            if (!BotMatchesCombatScope(requester, bot, scope, target))
                continue;

            if (ExecuteSilentBotCommand(requester, bot, command))
                ++executed;
        }
    }

    std::ostringstream payload;
    payload << scope
        << kFieldSeparator << UrlEncodeField(target)
        << kFieldSeparator << token
        << kFieldSeparator << executed
        << kFieldSeparator << UrlEncodeField(command);

    SendAddonPacket(requester, replyType, "COMBAT_ACK", payload.str());
}

void RunPositionCommand(Player* requester, ChatMsg replyType, std::string const& scopeValue, std::string const& encodedTarget, std::string const& requestToken, std::string const& encodedCommand)
{
    std::string const scope = ToUpper(Trim(scopeValue));
    std::string const target = Trim(UrlDecodeField(encodedTarget));
    std::string const token = Trim(requestToken);
    std::string const rawCommand = Trim(UrlDecodeField(encodedCommand));
    std::string const command = NormalizePositionCommand(rawCommand);
    uint32 executed = 0;

    if (IsAllowedPositionCommand(command) && (scope == "ALL" || scope == "RAID" || scope == "GROUP" || scope == "PARTY" || scope == "BOT"))
    {
        std::string rejectionReason;
        if (!AcceptGenericRunRequest(requester, "POSITION", token, rejectionReason))
        {
            SendProtocolError(requester, replyType, "RUN", "POSITION", token, rejectionReason);
            return;
        }

        for (Player* const bot : GetBridgeVisibleBots(requester))
        {
            if (!BotMatchesCombatScope(requester, bot, scope, target))
                continue;

            if (ApplyNativeDisperseCommand(requester, bot, command))
                ++executed;
        }
    }

    std::ostringstream payload;
    payload << scope
        << kFieldSeparator << UrlEncodeField(target)
        << kFieldSeparator << token
        << kFieldSeparator << executed
        << kFieldSeparator << UrlEncodeField(command);

    SendAddonPacket(requester, replyType, "POSITION_ACK", payload.str());
}

// MB_LOOT_RULE_ITEM_V1_BEGIN
void RunLootRuleItemCommand(
    Player* requester,
    ChatMsg replyType,
    std::string const& scopeValue,
    std::string const& encodedTarget,
    std::string const& requestToken,
    std::string const& actionValue,
    uint32 itemId)
{
    std::string const scope = ToUpper(Trim(scopeValue));
    std::string const target = Trim(UrlDecodeField(encodedTarget));
    std::string const token = Trim(requestToken);
    std::string const action = ToUpper(Trim(actionValue));
    std::string reason;
    uint32 matched = 0;
    uint32 changed = 0;
    bool ok = false;

    if (!ConsumeLootRuleItemRateLimit(requester))
        reason = "RATE_LIMIT";
    else if (!requester || !requester->GetSession())
        reason = "NO_REQUESTER_SESSION";
    else if (!requester->IsInWorld())
        reason = "REQUESTER_NOT_IN_WORLD";
    else if (!RegisterLootRuleItemToken(requester, token))
        reason = "DUPLICATE";
    else if (action != "ADD" && action != "REMOVE")
        reason = "BAD_ACTION";
    else if (!sObjectMgr->GetItemTemplate(itemId))
        reason = "INVALID_ITEM";
    else
    {
        std::vector<PlayerbotAI*> selected;
        for (Player* const bot : GetBridgeVisibleBots(requester))
        {
            if (!BotMatchesCombatScope(requester, bot, scope, target))
                continue;

            if (selected.size() >= kLootRuleItemMaxMatchedBots)
            {
                reason = "TOO_MANY_BOTS";
                break;
            }

            PlayerbotAI* const botAI = GetBotAI(bot);
            if (!botAI || !botAI->GetSecurity() ||
                !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
            {
                reason = "FORBIDDEN";
                break;
            }
            if (!bot->GetSession())
            {
                reason = "NO_BOT_SESSION";
                break;
            }
            if (!bot->IsInWorld())
            {
                reason = "BOT_NOT_IN_WORLD";
                break;
            }
            if (!bot->IsAlive())
            {
                reason = "BOT_DEAD";
                break;
            }
            if (!botAI->GetAiObjectContext())
            {
                reason = "NO_BOT_CONTEXT";
                break;
            }

            selected.push_back(botAI);
        }

        if (reason.empty() && selected.empty())
            reason = "NO_BOTS";
        else if (reason.empty())
        {
            matched = static_cast<uint32>(selected.size());
            std::vector<PlayerbotAI*> changedBots;
            changedBots.reserve(selected.size());

            for (PlayerbotAI* const botAI : selected)
            {
                AiObjectContext* const context = botAI->GetAiObjectContext();
                std::set<uint32>& alwaysLootItems =
                    context->GetValue<std::set<uint32>&>("always loot list")->Get();

                bool const needsChange =
                    action == "ADD"
                        ? alwaysLootItems.find(itemId) == alwaysLootItems.end()
                        : alwaysLootItems.find(itemId) != alwaysLootItems.end();
                if (needsChange)
                    changedBots.push_back(botAI);
            }

            if (!ReserveLootRuleItemPersistenceBudget(changedBots.size()))
                reason = "PERSISTENCE_BUSY";
            else
            {
                changed = static_cast<uint32>(changedBots.size());
                for (PlayerbotAI* const botAI : changedBots)
                {
                    AiObjectContext* const context = botAI->GetAiObjectContext();
                    std::set<uint32>& alwaysLootItems =
                        context->GetValue<std::set<uint32>&>("always loot list")->Get();

                    if (action == "ADD")
                        alwaysLootItems.insert(itemId);
                    else
                        alwaysLootItems.erase(itemId);

                    PlayerbotRepository::instance().Save(botAI);
                }

                ok = true;
                if (action == "ADD")
                    reason = changed == matched ? "ADDED" : (changed == 0 ? "ALREADY_PRESENT" : "PARTIAL");
                else
                    reason = changed == matched ? "REMOVED" : (changed == 0 ? "ALREADY_ABSENT" : "PARTIAL");
            }
        }
    }

    if (!ok)
    {
        matched = 0;
        changed = 0;
        if (reason.empty())
            reason = "FAILED";
    }

    std::ostringstream payload;
    payload << scope
        << kFieldSeparator << UrlEncodeField(target)
        << kFieldSeparator << token
        << kFieldSeparator << action
        << kFieldSeparator << itemId
        << kFieldSeparator << (ok ? "OK" : "ERR")
        << kFieldSeparator << UrlEncodeField(reason)
        << kFieldSeparator << matched
        << kFieldSeparator << changed;

    SendAddonPacket(requester, replyType, "LOOT_RULE_ITEM_RESULT", payload.str());
}
// MB_LOOT_RULE_ITEM_V1_END
void RunLootCommand(Player* requester, ChatMsg replyType, std::string const& scopeValue, std::string const& encodedTarget, std::string const& requestToken, std::string const& encodedCommand)
{
    std::string const scope = ToUpper(Trim(scopeValue));
    std::string const target = Trim(UrlDecodeField(encodedTarget));
    std::string const token = Trim(requestToken);
    std::string const rawCommand = Trim(UrlDecodeField(encodedCommand));
    std::string const command = NormalizeLootCommand(rawCommand);
    uint32 executed = 0;

    if (IsAllowedLootCommand(command) && (scope == "ALL" || scope == "RAID" || scope == "GROUP" || scope == "PARTY" || scope == "BOT"))
    {
        std::string rejectionReason;
        if (!AcceptGenericRunRequest(requester, "LOOT", token, rejectionReason))
        {
            SendProtocolError(requester, replyType, "RUN", "LOOT", token, rejectionReason);
            return;
        }

        for (Player* const bot : GetBridgeVisibleBots(requester))
        {
            if (!BotMatchesCombatScope(requester, bot, scope, target))
                continue;

            if (ExecuteSilentBotCommand(requester, bot, command))
                ++executed;
        }
    }

    std::ostringstream payload;
    payload << scope
        << kFieldSeparator << UrlEncodeField(target)
        << kFieldSeparator << token
        << kFieldSeparator << executed
        << kFieldSeparator << UrlEncodeField(command);

    SendAddonPacket(requester, replyType, "LOOT_ACK", payload.str());
}

ChatMsg NormalizeReplyChatType(uint32 type)
{
    switch (type)
    {
        case CHAT_MSG_PARTY:
        case CHAT_MSG_RAID:
        case CHAT_MSG_GUILD:
        case CHAT_MSG_OFFICER:
        case CHAT_MSG_WHISPER:
        case CHAT_MSG_CHANNEL:
            return static_cast<ChatMsg>(type);
        default:
            return CHAT_MSG_WHISPER;
    }
}

void SendAddonPacket(Player* player, ChatMsg chatType, std::string const& opcode, std::string const& payload)
{
    if (!player || !player->GetSession())
        return;

    std::string wire = std::string(kAddonEnvelope) + opcode;
    if (!payload.empty())
        wire += std::string(1, kFieldSeparator) + payload;

    if (BridgeConsoleLogsEnabled())
    {
        LOG_INFO(
            "playerbots",
            "MultiBotBridge TX player={} opcode={} payloadBytes={} wireBytes={} type={}",
            player->GetName(),
            SanitizeLogValue(opcode, kMaxOpcodeLength),
            payload.size(),
            wire.size(),
            static_cast<uint32>(chatType));
    }

    LogBridgePacketToFile("TX", player, opcode, payload.size(), wire.size(), static_cast<uint32>(chatType));

    WorldPacket data;
    ChatHandler::BuildChatPacket(data, chatType, LANG_ADDON, player, nullptr, wire.c_str());
    player->SendDirectMessage(&data);
}

bool SendStateAddonPacket(Player* player, ChatMsg chatType, std::string const& opcode, std::string const& payload)
{
    if (!player || !player->GetSession())
        return false;

    std::size_t const wireLength = GetAddonWireLength(opcode, payload);
    if (wireLength > kMaxBridgeWireLength)
    {
        LOG_INFO(
            "playerbots",
            "MultiBotBridge STATE TX rejected player={} opcode={} payloadBytes={} wireBytes={} maxWireBytes={}",
            player->GetName(),
            SanitizeLogValue(opcode, kMaxOpcodeLength),
            payload.size(),
            wireLength,
            kMaxBridgeWireLength);
        return false;
    }

    SendAddonPacket(player, chatType, opcode, payload);
    return true;
}

bool SendProtocolError(Player* player, ChatMsg chatType, std::string const& opcode, std::string const& requestType, std::string const& token, std::string const& reason)
{
    std::string const safeOpcode = IsValidProtocolName(opcode, kMaxOpcodeLength) ? ToUpper(opcode) : "";
    std::string const safeRequestType = IsValidProtocolName(requestType, kMaxRequestTypeLength) ? ToUpper(requestType) : "";
    std::string const safeToken = IsValidRequestToken(token) ? token : "";

    std::ostringstream payload;
    payload << UrlEncodeField(safeOpcode)
        << kFieldSeparator << UrlEncodeField(safeRequestType)
        << kFieldSeparator << safeToken
        << kFieldSeparator << UrlEncodeField(reason);

    SendAddonPacket(player, chatType, "ERR", payload.str());
    return true;
}

uint32 GetPct(uint32 current, uint32 max)
{
    if (!max)
        return 0;

    return static_cast<uint32>((current * 100u) / max);
}

bool IsBotInRequesterGroup(Player* requester, Player* bot)
{
    if (!requester || !bot)
        return false;

    Group* const group = requester->GetGroup();
    return group && bot->GetGroup() == group;
}

bool IsBotMasteredByRequester(Player* requester, Player* bot)
{
    if (!requester || !bot)
        return false;

    PlayerbotAI* const botAI = sPlayerbotsMgr.GetPlayerbotAI(bot);
    return botAI && botAI->GetMaster() == requester;
}

bool CanExposeRandomHolderBot(Player* requester, Player* bot)
{
    if (!requester || !bot)
        return false;

    if (!sPlayerbotsMgr.GetPlayerbotAI(bot))
        return false;

    if (!sRandomPlayerbotMgr.IsRandomBot(bot) && !sRandomPlayerbotMgr.IsAddclassBot(bot))
        return false;

    return IsBotMasteredByRequester(requester, bot) || IsBotInRequesterGroup(requester, bot);
}

// The PlayerBotMap key is the identity. Do not dereference a possibly
// map-remote Player merely to obtain the GUID for duplicate suppression.
void AppendBridgeVisibleBot(ObjectGuid const& botGuid, Player* bot,
    std::vector<Player*>& bots, std::set<ObjectGuid>& seen)
{
    if (!bot || !bot->IsInWorld())
        return;

    if (!seen.insert(botGuid).second)
        return;

    bots.push_back(bot);
}

std::vector<Player*> GetBridgeVisibleBots(Player* player)
{
    std::vector<Player*> bots;
    std::set<ObjectGuid> seen;

    if (!player)
        return bots;

    if (PlayerbotMgr* const mgr = sPlayerbotsMgr.GetPlayerbotMgr(player))
        for (PlayerBotMap::const_iterator it = mgr->GetPlayerBotsBegin(); it != mgr->GetPlayerBotsEnd(); ++it)
            AppendBridgeVisibleBot(it->first, it->second, bots, seen);

    for (PlayerBotMap::const_iterator it = sRandomPlayerbotMgr.GetPlayerBotsBegin(); it != sRandomPlayerbotMgr.GetPlayerBotsEnd(); ++it)
    {
        Player* const bot = it->second;
        if (CanExposeRandomHolderBot(player, bot))
            AppendBridgeVisibleBot(it->first, bot, bots, seen);
    }

    return bots;
}

Player* FindBotByName(Player* player, std::string const& botName)
{
    std::string const wantedName = Trim(botName);
    if (wantedName.empty())
        return nullptr;

    for (Player* const bot : GetBridgeVisibleBots(player))
    {
        if (bot->GetName() == wantedName)
            return bot;
    }

    return nullptr;
}

bool ConsumeWeaponEnchantDebugRateLimit(Player* requester)
{
    if (!requester)
        return false;

    static std::map<std::string, std::chrono::steady_clock::time_point> lastRequests;
    std::chrono::steady_clock::time_point const now = std::chrono::steady_clock::now();
    std::string const key = requester->GetName();

    auto const existing = lastRequests.find(key);
    if (existing != lastRequests.end() && now - existing->second < std::chrono::milliseconds(500))
        return false;

    lastRequests[key] = now;

    if (lastRequests.size() > 512)
    {
        for (auto it = lastRequests.begin(); it != lastRequests.end();)
        {
            if (it->first != key && now - it->second >= std::chrono::seconds(60))
                it = lastRequests.erase(it);
            else
                ++it;
        }
    }

    return true;
}

void SendWeaponEnchantDebugPacket(
    Player* requester,
    ChatMsg replyType,
    std::string const& botName,
    std::string const& token)
{
    std::string status = "OK";
    uint32 mainItem = 0;
    uint32 mainEnchant = 0;
    uint32 mainDuration = 0;
    uint32 offItem = 0;
    uint32 offEnchant = 0;
    uint32 offDuration = 0;

    Player* const bot = FindLocalVisibleEquipmentBot(requester, botName);
    if (!ConsumeWeaponEnchantDebugRateLimit(requester))
    {
        status = "RATE_LIMIT";
    }
    else if (!bot)
    {
        status = "BOT_NOT_VISIBLE";
    }
    else
    {
        PlayerbotAI* const botAI = GetBotAI(bot);
        if (!botAI || !botAI->GetSecurity() ||
            !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
        {
            status = "FORBIDDEN";
        }
        else
        {
            Item* const mainHand = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND);
            if (mainHand)
            {
                mainItem = mainHand->GetEntry();
                mainEnchant = mainHand->GetEnchantmentId(TEMP_ENCHANTMENT_SLOT);
                mainDuration = mainHand->GetEnchantmentDuration(TEMP_ENCHANTMENT_SLOT);
            }

            Item* const offHand = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_OFFHAND);
            if (offHand)
            {
                offItem = offHand->GetEntry();
                offEnchant = offHand->GetEnchantmentId(TEMP_ENCHANTMENT_SLOT);
                offDuration = offHand->GetEnchantmentDuration(TEMP_ENCHANTMENT_SLOT);
            }
        }
    }

    std::ostringstream payload;
    payload << token
        << kFieldSeparator << UrlEncodeField(bot ? bot->GetName() : Trim(botName))
        << kFieldSeparator << status
        << kFieldSeparator << mainItem
        << kFieldSeparator << mainEnchant
        << kFieldSeparator << mainDuration
        << kFieldSeparator << offItem
        << kFieldSeparator << offEnchant
        << kFieldSeparator << offDuration;

    SendAddonPacket(requester, replyType, "WEAPON_ENCHANT", payload.str());
}

bool ConsumeWarlockStoneStateRateLimit(Player* requester)
{
    if (!requester)
        return false;

    static std::map<std::string, std::chrono::steady_clock::time_point> lastRequests;
    std::chrono::steady_clock::time_point const now = std::chrono::steady_clock::now();
    std::string const key = requester->GetName();

    auto const existing = lastRequests.find(key);
    if (existing != lastRequests.end() && now - existing->second < std::chrono::milliseconds(500))
        return false;

    lastRequests[key] = now;

    if (lastRequests.size() > 512)
    {
        for (auto it = lastRequests.begin(); it != lastRequests.end();)
        {
            if (it->first != key && now - it->second >= std::chrono::seconds(60))
                it = lastRequests.erase(it);
            else
                ++it;
        }
    }

    return true;
}

void SendWarlockStoneStatePacket(
    Player* requester,
    ChatMsg replyType,
    std::string const& botName,
    std::string const& token)
{
    std::string status = "OK";
    std::string kind = "NONE";
    uint32 enchantId = 0;
    uint32 duration = 0;

    Player* const bot = FindLocalVisibleEquipmentBot(requester, botName);
    if (!ConsumeWarlockStoneStateRateLimit(requester))
    {
        status = "RATE_LIMIT";
    }
    else if (!bot)
    {
        status = "BOT_NOT_VISIBLE";
    }
    else
    {
        PlayerbotAI* const botAI = GetBotAI(bot);
        if (!botAI || !botAI->GetSecurity() ||
            !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
        {
            status = "FORBIDDEN";
        }
        else
        {
            Item* const mainHand = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND);
            if (mainHand)
            {
                enchantId = mainHand->GetEnchantmentId(TEMP_ENCHANTMENT_SLOT);
                duration = mainHand->GetEnchantmentDuration(TEMP_ENCHANTMENT_SLOT);
            }

            if (enchantId != 0)
                kind = ClassifyWarlockStoneEnchant(enchantId);
        }
    }

    std::ostringstream payload;
    payload << token
        << kFieldSeparator << UrlEncodeField(bot ? bot->GetName() : Trim(botName))
        << kFieldSeparator << status
        << kFieldSeparator << kind
        << kFieldSeparator << enchantId
        << kFieldSeparator << duration;

    SendAddonPacket(requester, replyType, "WARLOCK_STONE_STATE", payload.str());
}

std::string JoinStrategies(std::vector<std::string> const& strategies)
{
    std::ostringstream out;

    for (size_t index = 0; index < strategies.size(); ++index)
    {
        if (index)
            out << ", ";

        out << strategies[index];
    }

    return out.str();
}

// MB_ALT_ROSTER_DISCOVERY_V1_BEGIN
using AltRosterRateClock = std::chrono::steady_clock;
std::map<uint32, std::deque<AltRosterRateClock::time_point>> gAltRosterRequestRateStates;

bool ConsumeAltRosterRequestRateLimit(Player* requester)
{
    if (!requester)
        return false;

    AltRosterRateClock::time_point const now = AltRosterRateClock::now();
    uint32 const requesterKey = requester->GetGUID().GetCounter();

    auto pruneQueue = [now](std::deque<AltRosterRateClock::time_point>& attempts)
    {
        while (!attempts.empty() && now - attempts.front() >= kAltRosterRateWindow)
            attempts.pop_front();
    };

    auto it = gAltRosterRequestRateStates.find(requesterKey);
    if (it == gAltRosterRequestRateStates.end())
    {
        for (auto existing = gAltRosterRequestRateStates.begin(); existing != gAltRosterRequestRateStates.end();)
        {
            pruneQueue(existing->second);
            if (existing->second.empty())
                existing = gAltRosterRequestRateStates.erase(existing);
            else
                ++existing;
        }

        if (gAltRosterRequestRateStates.size() >= kAltRosterMaxRequesterStates)
            return false;

        it = gAltRosterRequestRateStates.emplace(
            requesterKey, std::deque<AltRosterRateClock::time_point>()).first;
    }

    std::deque<AltRosterRateClock::time_point>& attempts = it->second;
    pruneQueue(attempts);
    if (attempts.size() >= kAltRosterRateLimit)
        return false;

    attempts.push_back(now);
    return true;
}

void SendAltRosterPackets(Player* requester, ChatMsg replyType)
{
    if (!requester || !requester->GetSession())
        return;

    uint32 const accountId = requester->GetSession()->GetAccountId();
    uint32 const requesterGuid = requester->GetGUID().GetCounter();

    // MB_ALT_ROSTER_ONLINE_STATE_V1_BEGIN
    PlayerbotMgr* const playerbotMgr = sPlayerbotsMgr.GetPlayerbotMgr(requester);
    // MB_ALT_ROSTER_ONLINE_STATE_V1_END

    std::vector<std::string> entries;
    bool truncated = false;

    QueryResult result = CharacterDatabase.Query(
        "SELECT guid, name, class, level FROM characters "
        "WHERE account = {} AND deleteInfos_Name IS NULL ORDER BY guid",
        accountId);

    if (result)
    {
        do
        {
            Field* const fields = result->Fetch();
            uint32 const guid = fields[0].Get<uint32>();
            if (guid == requesterGuid)
                continue;

            if (entries.size() >= kMaxAltRosterEntries)
            {
                truncated = true;
                break;
            }

            std::string const name = fields[1].Get<std::string>();
            uint32 const classId = fields[2].Get<uint8>();
            uint32 const level = fields[3].Get<uint8>();
            bool const online = playerbotMgr && playerbotMgr->GetPlayerBot(guid) != nullptr;

            std::ostringstream entry;
            entry << guid
                << kFieldSeparator << UrlEncodeField(name)
                << kFieldSeparator << classId
                << kFieldSeparator << level
                << kFieldSeparator << (online ? "ONLINE" : "OFFLINE");

            std::string const payload = entry.str();
            if (!IsAddonPacketWithinBudget("ALT_ROSTER_ENTRY", payload))
            {
                truncated = true;
                continue;
            }

            entries.push_back(payload);
        }
        while (result->NextRow());
    }

    std::ostringstream framing;
    framing << entries.size() << kFieldSeparator << (truncated ? '1' : '0');

    SendAddonPacket(requester, replyType, "ALT_ROSTER_BEGIN", framing.str());
    for (std::string const& entry : entries)
        SendAddonPacket(requester, replyType, "ALT_ROSTER_ENTRY", entry);
    SendAddonPacket(requester, replyType, "ALT_ROSTER_END", framing.str());
}
// MB_ALT_ROSTER_DISCOVERY_V1_END

// MB_BOT_LIFECYCLE_V1_BEGIN
using BotLifecycleClock = std::chrono::steady_clock;

struct BotLifecyclePendingConnect
{
    BotLifecycleClock::time_point startedAt;
};

struct BotLifecycleRequesterState
{
    std::deque<BotLifecycleClock::time_point> requests;
    std::deque<std::pair<std::string, BotLifecycleClock::time_point>> recentTokens;
    std::map<uint32, BotLifecyclePendingConnect> pendingConnects;
};

std::map<uint32, BotLifecycleRequesterState> gBotLifecycleRequesterStates;

void PruneBotLifecycleRequesterState(
    BotLifecycleRequesterState& state,
    BotLifecycleClock::time_point const now)
{
    while (!state.requests.empty() && now - state.requests.front() >= kBotLifecycleRateWindow)
        state.requests.pop_front();

    while (!state.recentTokens.empty() && now - state.recentTokens.front().second >= kBotLifecycleReplayTtl)
        state.recentTokens.pop_front();

    while (state.recentTokens.size() > kBotLifecycleMaxRecentTokens)
        state.recentTokens.pop_front();

    for (auto it = state.pendingConnects.begin(); it != state.pendingConnects.end();)
    {
        if (now - it->second.startedAt >= kBotLifecyclePendingRetention)
            it = state.pendingConnects.erase(it);
        else
            ++it;
    }
}

BotLifecycleRequesterState* GetBotLifecycleRequesterState(
    Player* requester,
    bool create,
    BotLifecycleClock::time_point const now)
{
    if (!requester)
        return nullptr;

    uint32 const requesterKey = requester->GetGUID().GetCounter();
    auto it = gBotLifecycleRequesterStates.find(requesterKey);
    if (it != gBotLifecycleRequesterStates.end())
    {
        PruneBotLifecycleRequesterState(it->second, now);
        return &it->second;
    }

    if (!create)
        return nullptr;

    if (gBotLifecycleRequesterStates.size() >= kBotLifecycleMaxRequesterStates)
    {
        for (auto existing = gBotLifecycleRequesterStates.begin();
             existing != gBotLifecycleRequesterStates.end();)
        {
            PruneBotLifecycleRequesterState(existing->second, now);
            if (existing->second.requests.empty()
                && existing->second.recentTokens.empty()
                && existing->second.pendingConnects.empty())
            {
                existing = gBotLifecycleRequesterStates.erase(existing);
            }
            else
                ++existing;
        }
    }

    if (gBotLifecycleRequesterStates.size() >= kBotLifecycleMaxRequesterStates)
        return nullptr;

    it = gBotLifecycleRequesterStates.emplace(
        requesterKey, BotLifecycleRequesterState()).first;
    return &it->second;
}

std::map<uint32, std::deque<BotLifecycleClock::time_point>>
    gBotLifecycleQueryRequests;

bool ConsumeBotLifecycleQueryRateLimit(Player* requester)
{
    if (!requester)
        return false;

    BotLifecycleClock::time_point const now = BotLifecycleClock::now();
    uint32 const requesterKey = requester->GetGUID().GetCounter();

    auto it = gBotLifecycleQueryRequests.find(requesterKey);
    if (it == gBotLifecycleQueryRequests.end())
    {
        if (gBotLifecycleQueryRequests.size() >= kBotLifecycleMaxRequesterStates)
        {
            for (auto existing = gBotLifecycleQueryRequests.begin();
                 existing != gBotLifecycleQueryRequests.end();)
            {
                while (!existing->second.empty()
                    && now - existing->second.front() >= kBotLifecycleRateWindow)
                {
                    existing->second.pop_front();
                }

                if (existing->second.empty())
                    existing = gBotLifecycleQueryRequests.erase(existing);
                else
                    ++existing;
            }
        }

        if (gBotLifecycleQueryRequests.size() >= kBotLifecycleMaxRequesterStates)
            return false;

        it = gBotLifecycleQueryRequests.emplace(
            requesterKey,
            std::deque<BotLifecycleClock::time_point>()).first;
    }

    std::deque<BotLifecycleClock::time_point>& requests = it->second;
    while (!requests.empty()
        && now - requests.front() >= kBotLifecycleRateWindow)
    {
        requests.pop_front();
    }

    if (requests.size() >= kBotLifecycleQueryRateLimit)
        return false;

    requests.push_back(now);
    return true;
}

bool ConsumeBotLifecycleMutationRateLimit(Player* requester)
{
    BotLifecycleClock::time_point const now = BotLifecycleClock::now();
    BotLifecycleRequesterState* const state =
        GetBotLifecycleRequesterState(requester, true, now);
    if (!state)
        return false;

    if (state->requests.size() >= kBotLifecycleMutationRateLimit)
        return false;

    state->requests.push_back(now);
    return true;
}

bool RegisterBotLifecycleMutationToken(Player* requester, std::string const& token)
{
    if (!requester || !IsValidRequestToken(token))
        return false;

    BotLifecycleClock::time_point const now = BotLifecycleClock::now();
    BotLifecycleRequesterState* const state =
        GetBotLifecycleRequesterState(requester, true, now);
    if (!state)
        return false;

    for (auto const& recent : state->recentTokens)
        if (recent.first == token)
            return false;

    state->recentTokens.push_back({token, now});
    while (state->recentTokens.size() > kBotLifecycleMaxRecentTokens)
        state->recentTokens.pop_front();
    return true;
}

bool ResolveBotLifecycleTarget(
    Player* requester,
    uint32 lowGuid,
    ObjectGuid& targetGuid,
    CharacterCacheEntry const*& target,
    std::string& reason)
{
    target = nullptr;
    reason.clear();

    if (!requester || !requester->GetSession())
    {
        reason = "NO_SESSION";
        return false;
    }

    targetGuid = ObjectGuid::Create<HighGuid::Player>(lowGuid);
    if (targetGuid == requester->GetGUID())
    {
        reason = "SELF_TARGET";
        return false;
    }

    target = sCharacterCache->GetCharacterCacheByGuid(targetGuid);
    if (!target)
    {
        reason = "NOT_FOUND";
        return false;
    }

    return true;
}

enum class BotLifecycleScope
{
    Standard,
    GroupReconnect
};

bool IsBotLifecycleControlRelationAllowed(
    Player* requester,
    PlayerbotMgr* mgr,
    ObjectGuid const& targetGuid,
    CharacterCacheEntry const& target,
    BotLifecycleScope scope = BotLifecycleScope::Standard)
{
    if (!requester || !requester->GetSession() || !mgr)
        return false;

    if (scope == BotLifecycleScope::GroupReconnect)
    {
        Group const* group = requester->GetGroup();
        if (!group || targetGuid == requester->GetGUID() || !group->IsMember(targetGuid))
            return false;
    }

    uint32 const masterAccountId = requester->GetSession()->GetAccountId();
    bool const sameAccount =
        PLAYERBOT_CONFIG(AllowAccountBots, allowAccountBots)
        && target.AccountId == masterAccountId;

    Guild* const guild = scope == BotLifecycleScope::Standard && requester->GetGuildId()
        ? sGuildMgr->GetGuildById(requester->GetGuildId())
        : nullptr;
    bool const sameGuild =
        PLAYERBOT_CONFIG(AllowGuildBots, allowGuildBots)
        && guild
        && guild->GetMember(targetGuid);

    bool const addClassBot =
        sRandomPlayerbotMgr.IsAddclassBot(targetGuid.GetCounter());

    bool const linkedAccount =
        PLAYERBOT_CONFIG(AllowTrustedAccountBots, allowTrustedAccountBots)
        && mgr->IsAccountLinked(target.AccountId, masterAccountId);

    // MB_BOT_LIFECYCLE_GROUP_AUTHORIZATION_B1_V1_BEGIN
    return sameAccount || sameGuild || addClassBot || linkedAccount;
    // MB_BOT_LIFECYCLE_GROUP_AUTHORIZATION_B1_V1_END
}

bool GetBotLifecyclePendingConnect(
    Player* requester,
    uint32 lowGuid,
    bool& timedOut)
{
    timedOut = false;
    BotLifecycleClock::time_point const now = BotLifecycleClock::now();
    BotLifecycleRequesterState* const state =
        GetBotLifecycleRequesterState(requester, false, now);
    if (!state)
        return false;

    auto const it = state->pendingConnects.find(lowGuid);
    if (it == state->pendingConnects.end())
        return false;

    // MB_BOT_LIFECYCLE_INFLIGHT_RETENTION_B2_V1_BEGIN
    timedOut =
        now - it->second.startedAt >= kBotLifecycleConnectTimeout;

    return true;
    // MB_BOT_LIFECYCLE_INFLIGHT_RETENTION_B2_V1_END
}

void ClearBotLifecyclePendingConnect(Player* requester, uint32 lowGuid)
{
    BotLifecycleClock::time_point const now = BotLifecycleClock::now();
    BotLifecycleRequesterState* const state =
        GetBotLifecycleRequesterState(requester, false, now);
    if (state)
        state->pendingConnects.erase(lowGuid);
}

bool StartBotLifecyclePendingConnect(Player* requester, uint32 lowGuid)
{
    BotLifecycleClock::time_point const now = BotLifecycleClock::now();
    BotLifecycleRequesterState* const state =
        GetBotLifecycleRequesterState(requester, true, now);
    if (!state)
        return false;

    // MB_BOT_LIFECYCLE_INFLIGHT_RETENTION_B2_V1_BEGIN
    // GetBotLifecycleRequesterState() already prunes entries only after the
    // longer kBotLifecyclePendingRetention window. Timed-out reporting must
    // not release an asynchronous AddPlayerBot operation still in flight.
    if (state->pendingConnects.size() >= kBotLifecycleMaxPendingConnects)
    // MB_BOT_LIFECYCLE_INFLIGHT_RETENTION_B2_V1_END
        return false;

    state->pendingConnects[lowGuid] = {now};
    return true;
}

std::size_t CountBotLifecyclePendingConnects(Player* requester)
{
    BotLifecycleClock::time_point const now = BotLifecycleClock::now();
    BotLifecycleRequesterState* const state =
        GetBotLifecycleRequesterState(requester, false, now);
    if (!state)
        return 0;

    // MB_BOT_LIFECYCLE_INFLIGHT_RETENTION_B2_V1_BEGIN
    // Timed-out-but-retained connects still reserve bot capacity until
    // completion is observed or kBotLifecyclePendingRetention expires.
    return state->pendingConnects.size();
    // MB_BOT_LIFECYCLE_INFLIGHT_RETENTION_B2_V1_END
}

void SendBotLifecycleResultPacket(
    Player* requester,
    ChatMsg replyType,
    std::string const& requestToken,
    uint32 lowGuid,
    std::string const& name,
    std::string const& action,
    std::string const& status,
    std::string const& reason)
{
    if (!requester)
        return;

    std::ostringstream out;
    out << requestToken
        << kFieldSeparator << lowGuid
        << kFieldSeparator << UrlEncodeField(name)
        << kFieldSeparator << action
        << kFieldSeparator << status
        << kFieldSeparator << reason;

    SendAddonPacket(requester, replyType, "BOT_LIFECYCLE", out.str());
}

void SendBotLifecycleStatePacket(
    Player* requester,
    ChatMsg replyType,
    uint32 lowGuid,
    std::string const& requestToken)
{
    ObjectGuid targetGuid;
    CharacterCacheEntry const* target = nullptr;
    std::string resolveReason;
    if (!ResolveBotLifecycleTarget(
            requester, lowGuid, targetGuid, target, resolveReason))
    {
        std::ostringstream out;
        out << requestToken
            << kFieldSeparator << lowGuid
            << kFieldSeparator
            << kFieldSeparator << "OFFLINE"
            << kFieldSeparator << resolveReason;
        SendAddonPacket(
            requester, replyType, "BOT_LIFECYCLE_STATE", out.str());
        return;
    }

    PlayerbotMgr* const mgr = sPlayerbotsMgr.GetPlayerbotMgr(requester);
    if (!mgr)
    {
        std::ostringstream out;
        out << requestToken
            << kFieldSeparator << lowGuid
            << kFieldSeparator << UrlEncodeField(target->Name)
            << kFieldSeparator << "OFFLINE"
            << kFieldSeparator << "NO_MANAGER";
        SendAddonPacket(
            requester, replyType, "BOT_LIFECYCLE_STATE", out.str());
        return;
    }

    if (mgr->GetPlayerBot(targetGuid))
    {
        ClearBotLifecyclePendingConnect(requester, lowGuid);

        std::ostringstream out;
        out << requestToken
            << kFieldSeparator << lowGuid
            << kFieldSeparator << UrlEncodeField(target->Name)
            << kFieldSeparator << "ONLINE"
            << kFieldSeparator << "OK";
        SendAddonPacket(
            requester, replyType, "BOT_LIFECYCLE_STATE", out.str());
        return;
    }

    if (!IsBotLifecycleControlRelationAllowed(
            requester, mgr, targetGuid, *target))
    {
        std::ostringstream out;
        out << requestToken
            << kFieldSeparator << lowGuid
            << kFieldSeparator
            << kFieldSeparator << "OFFLINE"
            << kFieldSeparator << "FORBIDDEN";
        SendAddonPacket(
            requester, replyType, "BOT_LIFECYCLE_STATE", out.str());
        return;
    }

    bool timedOut = false;
    if (GetBotLifecyclePendingConnect(requester, lowGuid, timedOut))
    {
        std::ostringstream out;
        out << requestToken
            << kFieldSeparator << lowGuid
            << kFieldSeparator << UrlEncodeField(target->Name)
            << kFieldSeparator << "CONNECTING"
            << kFieldSeparator << "PENDING";
        SendAddonPacket(
            requester, replyType, "BOT_LIFECYCLE_STATE", out.str());
        return;
    }

    std::string reason = timedOut ? "TIMEOUT" : "OK";
    if (ObjectAccessor::FindConnectedPlayer(targetGuid))
        reason = "IN_USE";

    std::ostringstream out;
    out << requestToken
        << kFieldSeparator << lowGuid
        << kFieldSeparator << UrlEncodeField(target->Name)
        << kFieldSeparator << "OFFLINE"
        << kFieldSeparator << reason;
    SendAddonPacket(
        requester, replyType, "BOT_LIFECYCLE_STATE", out.str());
}

void RunBotLifecycleConnect(
    Player* requester,
    ChatMsg replyType,
    uint32 lowGuid,
    std::string const& requestToken,
    BotLifecycleScope scope)
{
    ObjectGuid targetGuid;
    CharacterCacheEntry const* target = nullptr;
    std::string reason;
    if (!ResolveBotLifecycleTarget(
            requester, lowGuid, targetGuid, target, reason))
    {
        SendBotLifecycleResultPacket(
            requester, replyType, requestToken, lowGuid, "",
            "CONNECT", "ERR", reason);
        return;
    }

    PlayerbotMgr* const mgr = sPlayerbotsMgr.GetPlayerbotMgr(requester);
    if (!mgr)
    {
        SendBotLifecycleResultPacket(
            requester, replyType, requestToken, lowGuid, target->Name,
            "CONNECT", "ERR", "NO_MANAGER");
        return;
    }

    // Never use a previous resolve or an existing pending login as authorization.
    bool const autoReconnect = scope == BotLifecycleScope::GroupReconnect;
    if (autoReconnect && !IsBotLifecycleControlRelationAllowed(
            requester, mgr, targetGuid, *target, scope))
    {
        SendBotLifecycleResultPacket(
            requester, replyType, requestToken, lowGuid, "",
            "CONNECT", "ERR", "FORBIDDEN");
        return;
    }

    if (mgr->GetPlayerBot(targetGuid))
    {
        ClearBotLifecyclePendingConnect(requester, lowGuid);
        SendBotLifecycleResultPacket(
            requester, replyType, requestToken, lowGuid, target->Name,
            "CONNECT", "OK", "ALREADY_ONLINE");
        return;
    }

    bool timedOut = false;
    if (GetBotLifecyclePendingConnect(requester, lowGuid, timedOut))
    {
        SendBotLifecycleResultPacket(
            requester, replyType, requestToken, lowGuid, target->Name,
            "CONNECT", "PENDING", "ALREADY_CONNECTING");
        return;
    }

    if (!autoReconnect && !IsBotLifecycleControlRelationAllowed(
            requester, mgr, targetGuid, *target, scope))
    {
        SendBotLifecycleResultPacket(
            requester, replyType, requestToken, lowGuid, target->Name,
            "CONNECT", "ERR", "FORBIDDEN");
        return;
    }

    if (ObjectAccessor::FindConnectedPlayer(targetGuid))
    {
        SendBotLifecycleResultPacket(
            requester, replyType, requestToken, lowGuid, target->Name,
            "CONNECT", "ERR", "IN_USE");
        return;
    }

    std::size_t const pendingCount =
        CountBotLifecyclePendingConnects(requester);
    uint32 const maxBots =
        uint32(PLAYERBOT_CONFIG(MaxAddedBots, maxAddedBots));
    if (mgr->GetPlayerbotsCount() + pendingCount >= maxBots)
    {
        SendBotLifecycleResultPacket(
            requester, replyType, requestToken, lowGuid, target->Name,
            "CONNECT", "ERR", "MAX_BOTS");
        return;
    }

    if (!StartBotLifecyclePendingConnect(requester, lowGuid))
    {
        SendBotLifecycleResultPacket(
            requester, replyType, requestToken, lowGuid, target->Name,
            "CONNECT", "ERR", "TOO_MANY_PENDING");
        return;
    }

    mgr->AddPlayerBot(
        targetGuid,
        requester->GetSession()->GetAccountId());

    if (mgr->GetPlayerBot(targetGuid))
    {
        ClearBotLifecyclePendingConnect(requester, lowGuid);
        SendBotLifecycleResultPacket(
            requester, replyType, requestToken, lowGuid, target->Name,
            "CONNECT", "OK", "ONLINE");
        return;
    }

    SendBotLifecycleResultPacket(
        requester, replyType, requestToken, lowGuid, target->Name,
        "CONNECT", "PENDING", "STARTED");
}

void RunBotLifecycleDisconnect(
    Player* requester,
    ChatMsg replyType,
    uint32 lowGuid,
    std::string const& requestToken)
{
    ObjectGuid targetGuid;
    CharacterCacheEntry const* target = nullptr;
    std::string reason;
    if (!ResolveBotLifecycleTarget(
            requester, lowGuid, targetGuid, target, reason))
    {
        SendBotLifecycleResultPacket(
            requester, replyType, requestToken, lowGuid, "",
            "DISCONNECT", "ERR", reason);
        return;
    }

    PlayerbotMgr* const mgr = sPlayerbotsMgr.GetPlayerbotMgr(requester);
    if (!mgr)
    {
        SendBotLifecycleResultPacket(
            requester, replyType, requestToken, lowGuid, target->Name,
            "DISCONNECT", "ERR", "NO_MANAGER");
        return;
    }

    Player* const bot = mgr->GetPlayerBot(targetGuid);
    if (!bot)
    {
        bool timedOut = false;
        if (GetBotLifecyclePendingConnect(
                requester, lowGuid, timedOut))
        {
            SendBotLifecycleResultPacket(
                requester, replyType, requestToken, lowGuid, target->Name,
                "DISCONNECT", "ERR", "CONNECTING");
            return;
        }

        ClearBotLifecyclePendingConnect(requester, lowGuid);
        SendBotLifecycleResultPacket(
            requester, replyType, requestToken, lowGuid, target->Name,
            "DISCONNECT", "OK", "ALREADY_OFFLINE");
        return;
    }

    mgr->LogoutPlayerBot(targetGuid);
    if (mgr->GetPlayerBot(targetGuid))
    {
        SendBotLifecycleResultPacket(
            requester, replyType, requestToken, lowGuid, target->Name,
            "DISCONNECT", "ERR", "STATE_MISMATCH");
        return;
    }

    ClearBotLifecyclePendingConnect(requester, lowGuid);
    SendBotLifecycleResultPacket(
        requester, replyType, requestToken, lowGuid, target->Name,
        "DISCONNECT", "OK", "OFFLINE");
}

// MB_BOT_GROUP_REMOVE_V1_BEGIN
void RunBotLifecycleDisconnectGroup(
    Player* requester,
    ChatMsg replyType,
    uint32 lowGuid,
    std::string const& requestToken)
{
    ObjectGuid targetGuid;
    CharacterCacheEntry const* target = nullptr;
    std::string reason;
    if (!ResolveBotLifecycleTarget(
            requester, lowGuid, targetGuid, target, reason))
    {
        SendBotLifecycleResultPacket(
            requester, replyType, requestToken, lowGuid, "",
            "DISCONNECT_GROUP", "ERR", reason);
        return;
    }

    PlayerbotMgr* const mgr = sPlayerbotsMgr.GetPlayerbotMgr(requester);
    if (!mgr)
    {
        SendBotLifecycleResultPacket(
            requester, replyType, requestToken, lowGuid, target->Name,
            "DISCONNECT_GROUP", "ERR", "NO_MANAGER");
        return;
    }

    Player* const bot = mgr->GetPlayerBot(targetGuid);
    if (!bot)
    {
        SendBotLifecycleResultPacket(
            requester, replyType, requestToken, lowGuid, target->Name,
            "DISCONNECT_GROUP", "ERR", "BOT_NOT_ONLINE");
        return;
    }

    Group* const group = requester->GetGroup();
    if (!group || bot->GetGroup() != group || !group->IsMember(targetGuid))
    {
        SendBotLifecycleResultPacket(
            requester, replyType, requestToken, lowGuid, target->Name,
            "DISCONNECT_GROUP", "ERR", "NOT_IN_GROUP");
        return;
    }

    if (group->isLFGGroup(true) || group->isBGGroup() || group->isBFGroup())
    {
        SendBotLifecycleResultPacket(
            requester, replyType, requestToken, lowGuid, target->Name,
            "DISCONNECT_GROUP", "ERR", "GROUP_UNSUPPORTED");
        return;
    }

    if (group->IsLeader(targetGuid))
    {
        SendBotLifecycleResultPacket(
            requester, replyType, requestToken, lowGuid, target->Name,
            "DISCONNECT_GROUP", "ERR", "TARGET_IS_LEADER");
        return;
    }

    if (requester->CanUninviteFromGroup(targetGuid) != ERR_PARTY_RESULT_OK)
    {
        SendBotLifecycleResultPacket(
            requester, replyType, requestToken, lowGuid, target->Name,
            "DISCONNECT_GROUP", "ERR", "FORBIDDEN");
        return;
    }

    Group* const originalGroup = group;

    mgr->LogoutPlayerBot(targetGuid);
    if (mgr->GetPlayerBot(targetGuid))
    {
        SendBotLifecycleResultPacket(
            requester, replyType, requestToken, lowGuid, target->Name,
            "DISCONNECT_GROUP", "ERR", "STATE_MISMATCH");
        return;
    }

    ClearBotLifecyclePendingConnect(requester, lowGuid);

    Group* const cleanupGroup = requester->GetGroup();
    if (cleanupGroup && cleanupGroup->IsMember(targetGuid))
    {
        if (cleanupGroup != originalGroup)
        {
            SendBotLifecycleResultPacket(
                requester, replyType, requestToken, lowGuid, target->Name,
                "DISCONNECT_GROUP", "ERR", "GROUP_CHANGED");
            return;
        }

        if (cleanupGroup->isLFGGroup(true)
            || cleanupGroup->isBGGroup()
            || cleanupGroup->isBFGroup())
        {
            SendBotLifecycleResultPacket(
                requester, replyType, requestToken, lowGuid, target->Name,
                "DISCONNECT_GROUP", "ERR", "GROUP_UNSUPPORTED");
            return;
        }

        if (cleanupGroup->IsLeader(targetGuid))
        {
            SendBotLifecycleResultPacket(
                requester, replyType, requestToken, lowGuid, target->Name,
                "DISCONNECT_GROUP", "ERR", "TARGET_IS_LEADER");
            return;
        }

        if (requester->CanUninviteFromGroup(targetGuid) != ERR_PARTY_RESULT_OK)
        {
            SendBotLifecycleResultPacket(
                requester, replyType, requestToken, lowGuid, target->Name,
                "DISCONNECT_GROUP", "ERR", "FORBIDDEN");
            return;
        }

        Player::RemoveFromGroup(
            cleanupGroup,
            targetGuid,
            GROUP_REMOVEMETHOD_KICK,
            requester->GetGUID());
    }

    Group* const verifyGroup = requester->GetGroup();
    if (verifyGroup && verifyGroup->IsMember(targetGuid))
    {
        SendBotLifecycleResultPacket(
            requester, replyType, requestToken, lowGuid, target->Name,
            "DISCONNECT_GROUP", "ERR", "GROUP_STATE_MISMATCH");
        return;
    }

    SendBotLifecycleResultPacket(
        requester, replyType, requestToken, lowGuid, target->Name,
        "DISCONNECT_GROUP", "OK", "OFFLINE_GROUP_REMOVED");
}
// MB_BOT_GROUP_REMOVE_V1_END


// MB_CREATOR_ADDCLASS_V1_BEGIN
void SendCreatorAddClassResultPacket(
    Player* requester,
    ChatMsg replyType,
    std::string const& requestToken,
    std::string const& className,
    std::string const& gender,
    std::string const& status,
    std::string const& reason)
{
    if (!requester)
        return;

    std::ostringstream out;
    out << requestToken
        << kFieldSeparator << className
        << kFieldSeparator << gender
        << kFieldSeparator << status
        << kFieldSeparator << UrlEncodeField(reason);

    SendAddonPacket(
        requester,
        replyType,
        "CREATOR_ADDCLASS",
        out.str());
}

void RunCreatorAddClassCommand(
    Player* requester,
    ChatMsg replyType,
    std::string const& requestToken,
    std::string const& className,
    std::string const& gender)
{
    if (!requester || !requester->GetSession())
    {
        SendCreatorAddClassResultPacket(
            requester, replyType, requestToken, className, gender,
            "ERR", "NO_SESSION");
        return;
    }

    PlayerbotMgr* const mgr = sPlayerbotsMgr.GetPlayerbotMgr(requester);
    if (!mgr)
    {
        SendCreatorAddClassResultPacket(
            requester, replyType, requestToken, className, gender,
            "ERR", "NO_MANAGER");
        return;
    }

    std::string command = "addclass " + className;
    if (gender != "random")
        command += " " + gender;

    std::vector<std::string> const messages =
        mgr->HandlePlayerbotCommand(command.c_str(), requester);

    std::string const successMessage = "Add class " + className;
    bool const success =
        std::find(messages.begin(), messages.end(), successMessage) != messages.end();

    std::string reason = "PLAYERBOTS_REJECTED";
    if (success)
        reason = "OK";
    else if (std::find(
                 messages.begin(),
                 messages.end(),
                 "You do not have permission to create bot by addclass command")
             != messages.end())
        reason = "NOT_ALLOWED";
    else if (std::find(
                 messages.begin(),
                 messages.end(),
                 "Your level is too low to summon Deathknight")
             != messages.end())
        reason = "DK_LEVEL_TOO_LOW";
    else if (std::find(
                 messages.begin(),
                 messages.end(),
                 "Add class failed, no available characters!")
             != messages.end())
        reason = "NO_AVAILABLE";
    else if (messages.empty())
        reason = "NO_RESULT";

    SendCreatorAddClassResultPacket(
        requester,
        replyType,
        requestToken,
        className,
        gender,
        success ? "OK" : "ERR",
        reason);
}
// MB_CREATOR_ADDCLASS_V1_END
// MB_CREATOR_INIT_AUTO_V1_BEGIN
enum class CreatorInitAutoOutcome
{
    Initialized,
    Skipped,
    Failed
};

// MB_CREATOR_INIT_AUTO_FEEDBACK_V1_BEGIN
struct CreatorInitAutoFeedbackSnapshot
{
    std::set<ObjectGuid> equippedItemGuids;
    uint32 ammoEntry = 0;
};

struct CreatorInitAutoFeedbackItem
{
    std::string kind;
    std::string itemLink;
};

CreatorInitAutoFeedbackSnapshot BuildCreatorInitAutoFeedbackSnapshot(Player* bot)
{
    CreatorInitAutoFeedbackSnapshot snapshot;
    if (!bot)
        return snapshot;

    for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
        if (Item* const item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
            snapshot.equippedItemGuids.insert(item->GetGUID());

    for (uint8 slot = INVENTORY_SLOT_BAG_START; slot < INVENTORY_SLOT_BAG_END; ++slot)
        if (Item* const item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
            snapshot.equippedItemGuids.insert(item->GetGUID());

    snapshot.ammoEntry = bot->GetUInt32Value(PLAYER_AMMO_ID);
    return snapshot;
}

std::vector<CreatorInitAutoFeedbackItem> BuildCreatorInitAutoFeedbackItems(
    Player* bot,
    CreatorInitAutoFeedbackSnapshot const& before)
{
    std::vector<CreatorInitAutoFeedbackItem> items;
    if (!bot)
        return items;

    auto appendNewItem = [&](Item* item, char const* kind)
    {
        if (!item || before.equippedItemGuids.find(item->GetGUID()) != before.equippedItemGuids.end())
            return;

        ItemTemplate const* const proto = item->GetTemplate();
        if (!proto)
            return;

        CreatorInitAutoFeedbackItem feedback;
        feedback.kind = kind;
        feedback.itemLink = ChatHelper::FormatItem(proto, 1);
        if (!feedback.itemLink.empty())
            items.push_back(feedback);
    };

    for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
        appendNewItem(bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot), "EQUIP");

    for (uint8 slot = INVENTORY_SLOT_BAG_START; slot < INVENTORY_SLOT_BAG_END; ++slot)
        appendNewItem(bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot), "BAG");

    uint32 const afterAmmo = bot->GetUInt32Value(PLAYER_AMMO_ID);
    if (afterAmmo && afterAmmo != before.ammoEntry)
    {
        if (ItemTemplate const* const proto = sObjectMgr->GetItemTemplate(afterAmmo))
        {
            CreatorInitAutoFeedbackItem feedback;
            feedback.kind = "AMMO";
            feedback.itemLink = ChatHelper::FormatItem(proto, 1);
            if (!feedback.itemLink.empty())
                items.push_back(feedback);
        }
    }

    return items;
}

bool SendCreatorInitAutoFeedbackItemPacket(
    Player* requester,
    ChatMsg replyType,
    std::string const& requestToken,
    std::string const& botName,
    CreatorInitAutoFeedbackItem const& item)
{
    if (!requester || !IsValidRequestToken(requestToken) || botName.empty() || botName.size() > kMaxBotNameLength)
        return false;

    if (item.kind != "EQUIP" && item.kind != "BAG" && item.kind != "AMMO")
        return false;

    std::string const encodedBotName = UrlEncodeField(botName);
    std::string const encodedItemLink = UrlEncodeField(item.itemLink);
    if (encodedBotName.size() > kMaxEncodedFieldLength || encodedItemLink.size() > kMaxEncodedFieldLength)
        return false;

    std::ostringstream payload;
    payload << requestToken
        << kFieldSeparator << encodedBotName
        << kFieldSeparator << item.kind
        << kFieldSeparator << encodedItemLink;

    return SendStateAddonPacket(requester, replyType, "CREATOR_INIT_AUTO_ITEM", payload.str());
}

void SendCreatorInitAutoFeedbackPackets(
    Player* requester,
    ChatMsg replyType,
    std::string const& requestToken,
    Player* bot,
    CreatorInitAutoFeedbackSnapshot const& before)
{
    if (!requester || !bot)
        return;

    std::vector<CreatorInitAutoFeedbackItem> const items = BuildCreatorInitAutoFeedbackItems(bot, before);
    for (CreatorInitAutoFeedbackItem const& item : items)
    {
        if (!SendCreatorInitAutoFeedbackItemPacket(requester, replyType, requestToken, bot->GetName(), item))
        {
            LOG_INFO(
                "playerbots",
                "MultiBotBridge CREATOR_INIT_AUTO_ITEM skipped player={} bot={} kind={} reason=PACKET_BUDGET",
                requester->GetName(),
                bot->GetName(),
                item.kind);
        }
    }
}
// MB_CREATOR_INIT_AUTO_FEEDBACK_V1_END

bool ConsumeCreatorInitAutoRateLimit(Player* requester)
{
    using Clock = std::chrono::steady_clock;
    static std::map<uint32, Clock::time_point> states;

    if (!requester)
        return false;

    Clock::time_point const now = Clock::now();
    uint32 const requesterKey = requester->GetGUID().GetCounter();

    auto existingIt = states.find(requesterKey);
    if (existingIt != states.end())
    {
        if (now - existingIt->second < kCreatorInitAutoRateWindow)
            return false;

        states.erase(existingIt);
    }

    if (states.size() >= kCreatorInitAutoMaxRequesterStates)
    {
        for (auto stateIt = states.begin(); stateIt != states.end();)
        {
            if (now - stateIt->second >= kCreatorInitAutoRateWindow)
                stateIt = states.erase(stateIt);
            else
                ++stateIt;
        }
    }

    if (states.size() >= kCreatorInitAutoMaxRequesterStates)
        return false;

    states[requesterKey] = now;
    return true;
}

void SendCreatorInitAutoResultPacket(
    Player* requester,
    ChatMsg replyType,
    std::string const& requestToken,
    std::string const& mode,
    std::string const& status,
    std::string const& reason,
    uint32 total,
    uint32 initialized,
    uint32 skipped,
    uint32 failed)
{
    if (!requester)
        return;

    std::ostringstream out;
    out << requestToken
        << kFieldSeparator << mode
        << kFieldSeparator << status
        << kFieldSeparator << UrlEncodeField(reason)
        << kFieldSeparator << total
        << kFieldSeparator << initialized
        << kFieldSeparator << skipped
        << kFieldSeparator << failed;

    SendAddonPacket(requester, replyType, "CREATOR_INIT_AUTO", out.str());
}

CreatorInitAutoOutcome ClassifyCreatorInitAutoResult(
    std::string const& result,
    std::string& reason)
{
    if (result.rfind("ok", 0) == 0)
    {
        reason = "OK";
        return CreatorInitAutoOutcome::Initialized;
    }

    if (result == "ERROR: You can only use this command on addclass bots.")
    {
        reason = "NOT_ADDCLASS";
        return CreatorInitAutoOutcome::Skipped;
    }

    if (result == "bot not found")
    {
        reason = "NOT_BOT";
        return CreatorInitAutoOutcome::Skipped;
    }

    if (result == "ERROR: You can not use this command during combat.")
    {
        reason = "COMBAT";
        return CreatorInitAutoOutcome::Failed;
    }

    if (result == "Initialization already in progress, please wait.")
    {
        reason = "IN_PROGRESS";
        return CreatorInitAutoOutcome::Failed;
    }

    if (result == "bot system is disabled")
    {
        reason = "DISABLED";
        return CreatorInitAutoOutcome::Failed;
    }

    reason = "PLAYERBOTS_REJECTED";
    return CreatorInitAutoOutcome::Failed;
}

std::string RunCreatorInitAutoForGuid(
    PlayerbotMgr* mgr,
    Player* requester,
    ObjectGuid targetGuid)
{
    if (!mgr || !requester || !requester->GetSession())
        return "bot not found";

    return mgr->ProcessBotCommand(
        "init=auto",
        targetGuid,
        requester->GetGUID(),
        requester->CanBeGameMaster(),
        requester->GetSession()->GetAccountId(),
        requester->GetGuildId());
}

bool ResolveBotLifecycleTargetByName(
    Player* requester,
    std::string const& requestedName,
    ObjectGuid& targetGuid,
    CharacterCacheEntry const*& target);

void RunCreatorInitAutoTarget(
    Player* requester,
    ChatMsg replyType,
    std::string const& requestToken,
    std::string const& targetName)
{
    if (!requester || !requester->GetSession())
    {
        SendCreatorInitAutoResultPacket(
            requester, replyType, requestToken, "TARGET",
            "ERR", "NO_SESSION", 0, 0, 0, 0);
        return;
    }

    PlayerbotMgr* const mgr = sPlayerbotsMgr.GetPlayerbotMgr(requester);
    if (!mgr)
    {
        SendCreatorInitAutoResultPacket(
            requester, replyType, requestToken, "TARGET",
            "ERR", "NO_MANAGER", 0, 0, 0, 0);
        return;
    }

    ObjectGuid targetGuid;
    CharacterCacheEntry const* target = nullptr;
    if (!ResolveBotLifecycleTargetByName(requester, targetName, targetGuid, target))
    {
        SendCreatorInitAutoResultPacket(
            requester, replyType, requestToken, "TARGET",
            "ERR", "NOT_ALLOWED", 0, 0, 0, 0);
        return;
    }

    Player* const botBefore = mgr->GetPlayerBot(targetGuid);
    if (!botBefore)
    {
        SendCreatorInitAutoResultPacket(
            requester, replyType, requestToken, "TARGET",
            "ERR", "NOT_CONTROLLED", 1, 0, 1, 0);
        return;
    }

    CreatorInitAutoFeedbackSnapshot const feedbackBefore = BuildCreatorInitAutoFeedbackSnapshot(botBefore);
    std::string result = RunCreatorInitAutoForGuid(mgr, requester, targetGuid);
    if (Player* const botAfter = mgr->GetPlayerBot(targetGuid))
        SendCreatorInitAutoFeedbackPackets(requester, replyType, requestToken, botAfter, feedbackBefore);

    std::string reason;
    CreatorInitAutoOutcome const outcome = ClassifyCreatorInitAutoResult(result, reason);

    uint32 const initialized = outcome == CreatorInitAutoOutcome::Initialized ? 1 : 0;
    uint32 const skipped = outcome == CreatorInitAutoOutcome::Skipped ? 1 : 0;
    uint32 const failed = outcome == CreatorInitAutoOutcome::Failed ? 1 : 0;
    std::string const status = initialized == 1 ? "OK" : "ERR";

    SendCreatorInitAutoResultPacket(
        requester, replyType, requestToken, "TARGET",
        status, reason, 1, initialized, skipped, failed);
}

void RunCreatorInitAutoGroup(
    Player* requester,
    ChatMsg replyType,
    std::string const& requestToken)
{
    if (!requester || !requester->GetSession())
    {
        SendCreatorInitAutoResultPacket(
            requester, replyType, requestToken, "GROUP",
            "ERR", "NO_SESSION", 0, 0, 0, 0);
        return;
    }

    PlayerbotMgr* const mgr = sPlayerbotsMgr.GetPlayerbotMgr(requester);
    if (!mgr)
    {
        SendCreatorInitAutoResultPacket(
            requester, replyType, requestToken, "GROUP",
            "ERR", "NO_MANAGER", 0, 0, 0, 0);
        return;
    }

    Group* const group = requester->GetGroup();
    if (!group)
    {
        SendCreatorInitAutoResultPacket(
            requester, replyType, requestToken, "GROUP",
            "ERR", "NO_GROUP", 0, 0, 0, 0);
        return;
    }

    Group::MemberSlotList slots = group->GetMemberSlots();
    uint32 total = 0;
    uint32 initialized = 0;
    uint32 skipped = 0;
    uint32 failed = 0;

    for (Group::member_citerator i = slots.begin(); i != slots.end(); ++i)
    {
        ObjectGuid const memberGuid = i->guid;
        if (memberGuid == requester->GetGUID())
            continue;

        ++total;

        Player* const botBefore = mgr->GetPlayerBot(memberGuid);
        if (!botBefore)
        {
            ++skipped;
            continue;
        }

        CreatorInitAutoFeedbackSnapshot const feedbackBefore = BuildCreatorInitAutoFeedbackSnapshot(botBefore);
        std::string result = RunCreatorInitAutoForGuid(mgr, requester, memberGuid);
        if (Player* const botAfter = mgr->GetPlayerBot(memberGuid))
            SendCreatorInitAutoFeedbackPackets(requester, replyType, requestToken, botAfter, feedbackBefore);

        std::string reason;
        CreatorInitAutoOutcome const outcome = ClassifyCreatorInitAutoResult(result, reason);

        if (outcome == CreatorInitAutoOutcome::Initialized)
            ++initialized;
        else if (outcome == CreatorInitAutoOutcome::Skipped)
            ++skipped;
        else
            ++failed;
    }

    std::string status;
    std::string reason;
    if (initialized > 0)
    {
        status = "OK";
        reason = failed > 0 ? "PARTIAL" : "OK";
    }
    else
    {
        status = "ERR";
        reason = failed > 0 ? "FAILED" : "NO_ELIGIBLE";
    }

    SendCreatorInitAutoResultPacket(
        requester, replyType, requestToken, "GROUP",
        status, reason, total, initialized, skipped, failed);
}
// MB_CREATOR_INIT_AUTO_V1_END
// MB_BOT_GROUP_LIFECYCLE_V1_BEGIN
void SendBotGroupLifecycleResultPacket(
    Player* requester,
    ChatMsg replyType,
    std::string const& requestToken,
    std::string const& action,
    std::string const& status,
    uint32 matched,
    uint32 succeeded,
    uint32 pending,
    uint32 skipped,
    uint32 failed,
    std::string const& reason)
{
    if (!requester)
        return;

    std::ostringstream out;
    out << requestToken
        << kFieldSeparator << action
        << kFieldSeparator << status
        << kFieldSeparator << matched
        << kFieldSeparator << succeeded
        << kFieldSeparator << pending
        << kFieldSeparator << skipped
        << kFieldSeparator << failed
        << kFieldSeparator << UrlEncodeField(reason);

    SendAddonPacket(
        requester,
        replyType,
        "BOT_GROUP_LIFECYCLE",
        out.str());
}

void RunBotGroupLifecycleCommand(
    Player* requester,
    ChatMsg replyType,
    std::string const& requestToken,
    std::string const& action)
{
    if (!requester || !requester->GetSession())
    {
        SendBotGroupLifecycleResultPacket(
            requester, replyType, requestToken, action,
            "ERR", 0, 0, 0, 0, 0, "NO_SESSION");
        return;
    }

    Group* const originalGroup = requester->GetGroup();
    if (!originalGroup)
    {
        SendBotGroupLifecycleResultPacket(
            requester, replyType, requestToken, action,
            "ERR", 0, 0, 0, 0, 0, "NO_GROUP");
        return;
    }

    std::vector<ObjectGuid> targets;
    Group::MemberSlotList const slots = originalGroup->GetMemberSlots();
    targets.reserve(slots.size());

    for (Group::member_citerator it = slots.begin(); it != slots.end(); ++it)
    {
        ObjectGuid const memberGuid = it->guid;
        if (memberGuid == requester->GetGUID())
            continue;

        targets.push_back(memberGuid);
    }

    uint32 const matched = uint32(targets.size());
    if (targets.size() > 39)
    {
        SendBotGroupLifecycleResultPacket(
            requester, replyType, requestToken, action,
            "ERR", matched, 0, 0, 0, matched, "TOO_MANY_TARGETS");
        return;
    }

    if (targets.empty())
    {
        SendBotGroupLifecycleResultPacket(
            requester, replyType, requestToken, action,
            "OK", 0, 0, 0, 0, 0, "EMPTY_GROUP");
        return;
    }

    PlayerbotMgr* const mgr = sPlayerbotsMgr.GetPlayerbotMgr(requester);
    if (!mgr)
    {
        SendBotGroupLifecycleResultPacket(
            requester, replyType, requestToken, action,
            "ERR", matched, 0, 0, 0, matched, "NO_MANAGER");
        return;
    }

    uint32 succeeded = 0;
    uint32 pending = 0;
    uint32 skipped = 0;
    uint32 failed = 0;
    bool groupChanged = false;

    for (std::size_t index = 0; index < targets.size(); ++index)
    {
        if (requester->GetGroup() != originalGroup)
        {
            failed += uint32(targets.size() - index);
            groupChanged = true;
            break;
        }

        ObjectGuid const targetGuid = targets[index];
        uint32 const lowGuid = targetGuid.GetCounter();

        if (action == "DISCONNECT")
        {
            Player* const bot = mgr->GetPlayerBot(targetGuid);
            if (!bot)
            {
                ++skipped;
                continue;
            }

            // Keep the historical remove-* semantics: Playerbots owns logout
            // and group membership is not forcibly removed by the Bridge.
            mgr->LogoutPlayerBot(targetGuid);
            if (mgr->GetPlayerBot(targetGuid))
            {
                ++failed;
                continue;
            }

            ClearBotLifecyclePendingConnect(requester, lowGuid);
            ++succeeded;
            continue;
        }

        ObjectGuid resolvedGuid;
        CharacterCacheEntry const* target = nullptr;
        std::string resolveReason;
        if (!ResolveBotLifecycleTarget(
                requester, lowGuid, resolvedGuid, target, resolveReason)
            || resolvedGuid != targetGuid
            || !target)
        {
            ++skipped;
            continue;
        }

        if (mgr->GetPlayerBot(targetGuid))
        {
            ClearBotLifecyclePendingConnect(requester, lowGuid);
            ++succeeded;
            continue;
        }

        bool timedOut = false;
        if (GetBotLifecyclePendingConnect(requester, lowGuid, timedOut))
        {
            ++pending;
            continue;
        }

        if (!IsBotLifecycleControlRelationAllowed(
                requester, mgr, targetGuid, *target))
        {
            ++skipped;
            continue;
        }

        if (ObjectAccessor::FindConnectedPlayer(targetGuid))
        {
            ++skipped;
            continue;
        }

        std::size_t const pendingCount =
            CountBotLifecyclePendingConnects(requester);
        uint32 const maxBots =
            uint32(PLAYERBOT_CONFIG(MaxAddedBots, maxAddedBots));
        if (mgr->GetPlayerbotsCount() + pendingCount >= maxBots)
        {
            ++failed;
            continue;
        }

        if (!StartBotLifecyclePendingConnect(requester, lowGuid))
        {
            ++failed;
            continue;
        }

        // Do not bypass mod-playerbots. AddPlayerBot performs its own
        // ownership, max-bot, loading and asynchronous login checks.
        mgr->AddPlayerBot(
            targetGuid,
            requester->GetSession()->GetAccountId());

        if (mgr->GetPlayerBot(targetGuid))
        {
            ClearBotLifecyclePendingConnect(requester, lowGuid);
            ++succeeded;
        }
        else
            ++pending;
    }

    std::string status = failed == 0 ? "OK" : "ERR";
    std::string reason = "OK";
    if (groupChanged)
        reason = "GROUP_CHANGED";
    else if (failed != 0)
        reason = (succeeded + pending + skipped) != 0 ? "PARTIAL" : "FAILED";

    SendBotGroupLifecycleResultPacket(
        requester,
        replyType,
        requestToken,
        action,
        status,
        matched,
        succeeded,
        pending,
        skipped,
        failed,
        reason);
}
// MB_BOT_GROUP_LIFECYCLE_V1_END

// MB_BOT_TARGET_RESOLVE_V1_BEGIN
void SendBotTargetResolvePacket(
    Player* requester,
    ChatMsg replyType,
    std::string const& requestToken,
    std::string const& status,
    std::string const& reason,
    std::string const& canonicalName,
    uint32 lowGuid,
    std::string const& lifecycleState)
{
    std::ostringstream out;
    out << requestToken
        << kFieldSeparator << status
        << kFieldSeparator << reason
        << kFieldSeparator << UrlEncodeField(canonicalName)
        << kFieldSeparator << lowGuid
        << kFieldSeparator << lifecycleState;

    SendAddonPacket(requester, replyType, "BOT_TARGET_RESOLVE", out.str());
}

bool ResolveBotLifecycleTargetByName(
    Player* requester,
    std::string const& requestedName,
    ObjectGuid& targetGuid,
    CharacterCacheEntry const*& target)
{
    target = nullptr;

    if (!requester || !requester->GetSession())
        return false;

    std::string normalizedName = requestedName;
    if (normalizedName != Trim(normalizedName))
        return false;

    if (!normalizePlayerName(normalizedName))
        return false;

    targetGuid = sCharacterCache->GetCharacterGuidByName(normalizedName);
    if (targetGuid.IsEmpty() || targetGuid == requester->GetGUID())
        return false;

    target = sCharacterCache->GetCharacterCacheByGuid(targetGuid);
    return target != nullptr;
}

void RunBotTargetResolveRequest(
    Player* requester,
    ChatMsg replyType,
    std::string const& requestedName,
    std::string const& requestToken,
    BotLifecycleScope scope)
{
    ObjectGuid targetGuid;
    CharacterCacheEntry const* target = nullptr;

    if (!ResolveBotLifecycleTargetByName(requester, requestedName, targetGuid, target))
    {
        SendBotTargetResolvePacket(
            requester, replyType, requestToken,
            "ERR", "NOT_ALLOWED", "", 0, "UNKNOWN");
        return;
    }

    PlayerbotMgr* const mgr = sPlayerbotsMgr.GetPlayerbotMgr(requester);
    if (!mgr || !IsBotLifecycleControlRelationAllowed(
            requester, mgr, targetGuid, *target, scope))
    {
        SendBotTargetResolvePacket(
            requester, replyType, requestToken,
            "ERR", "NOT_ALLOWED", "", 0, "UNKNOWN");
        return;
    }

    uint32 const lowGuid = targetGuid.GetCounter();

    if (mgr->GetPlayerBot(targetGuid))
    {
        ClearBotLifecyclePendingConnect(requester, lowGuid);
        SendBotTargetResolvePacket(
            requester, replyType, requestToken,
            "OK", "OK", target->Name, lowGuid, "ONLINE");
        return;
    }

    bool timedOut = false;
    if (GetBotLifecyclePendingConnect(requester, lowGuid, timedOut))
    {
        SendBotTargetResolvePacket(
            requester, replyType, requestToken,
            "OK", "PENDING", target->Name, lowGuid, "CONNECTING");
        return;
    }

    std::string reason = timedOut ? "TIMEOUT" : "OK";
    if (ObjectAccessor::FindConnectedPlayer(targetGuid))
        reason = "IN_USE";

    SendBotTargetResolvePacket(
        requester, replyType, requestToken,
        "OK", reason, target->Name, lowGuid, "OFFLINE");
}
// MB_BOT_TARGET_RESOLVE_V1_END
// MB_BOT_LIFECYCLE_V1_END

// MB_BOT_RESET_V1_BEGIN
bool ApplyNativeBotReset(Player* requester, Player* bot, std::string const& operation)
{
    if (!requester || !bot || !requester->GetSession() || !bot->GetSession() ||
        !requester->IsInWorld() || !bot->IsInWorld())
    {
        return false;
    }

    PlayerbotAI* const botAI = GetBotAI(bot);
    if (!botAI || !botAI->GetSecurity() ||
        !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
    {
        return false;
    }

    if (operation == "ACTIONS")
    {
        botAI->Reset(true);
        return true;
    }

    if (operation == "AI")
    {
        SetPlayerbotFeedbackRoute(botAI, requester, true);
        bool const executed = botAI->DoSpecificAction(
            "reset botAI",
            Event("reset botAI", "", requester),
            true);
        SetPlayerbotFeedbackRoute(botAI, requester, false);
        return executed;
    }

    return false;
}

// MB_BOT_RESET_ITEM_V1_BEGIN
bool SendBotResetItem(
    Player* requester,
    ChatMsg replyType,
    std::string const& requestToken,
    std::string const& operation,
    std::string const& botName,
    bool applied)
{
    std::ostringstream payload;
    payload << requestToken
        << kFieldSeparator << operation
        << kFieldSeparator << UrlEncodeField(botName)
        << kFieldSeparator << (applied ? "OK" : "ERR");

    return SendStateAddonPacket(requester, replyType, "BOT_RESET_ITEM", payload.str());
}
// MB_BOT_RESET_ITEM_V1_END

void SendBotResetAck(
    Player* requester,
    ChatMsg replyType,
    std::string const& requestToken,
    std::string const& scope,
    std::string const& operation,
    uint32 matched,
    uint32 succeeded,
    uint32 failed,
    std::string const& reason)
{
    std::ostringstream payload;
    payload << requestToken
        << kFieldSeparator << scope
        << kFieldSeparator << operation
        << kFieldSeparator << matched
        << kFieldSeparator << succeeded
        << kFieldSeparator << failed
        << kFieldSeparator << UrlEncodeField(reason);

    SendAddonPacket(requester, replyType, "BOT_RESET_ACK", payload.str());
}

void RunBotResetCommand(
    Player* requester,
    ChatMsg replyType,
    std::string const& requestToken,
    std::string const& scope,
    std::string const& operation,
    std::string const& targetName)
{
    if (scope == "TARGET")
    {
        PlayerbotMgr* const mgr = requester ? sPlayerbotsMgr.GetPlayerbotMgr(requester) : nullptr;
        if (!mgr)
        {
            SendBotResetAck(
                requester, replyType, requestToken, scope, operation, 0, 0, 0, "FAILED");
            return;
        }

        ObjectGuid targetGuid;
        CharacterCacheEntry const* target = nullptr;
        if (!ResolveBotLifecycleTargetByName(requester, targetName, targetGuid, target))
        {
            SendBotResetAck(
                requester, replyType, requestToken, scope, operation, 0, 0, 0, "NOT_ALLOWED");
            return;
        }

        Player* const bot = mgr->GetPlayerBot(targetGuid);
        if (!bot)
        {
            SendBotResetAck(
                requester, replyType, requestToken, scope, operation, 0, 0, 0, "NOT_CONTROLLED");
            return;
        }

        bool const applied = ApplyNativeBotReset(requester, bot, operation);
        SendBotResetItem(
            requester,
            replyType,
            requestToken,
            operation,
            bot->GetName(),
            applied);
        SendBotResetAck(
            requester,
            replyType,
            requestToken,
            scope,
            operation,
            1,
            applied ? 1 : 0,
            applied ? 0 : 1,
            applied ? "OK" : "FAILED");
        return;
    }

    Group* const requesterGroup = requester ? requester->GetGroup() : nullptr;
    if (!requesterGroup)
    {
        SendBotResetAck(
            requester, replyType, requestToken, scope, operation, 0, 0, 0, "NO_GROUP");
        return;
    }

    uint32 matched = 0;
    uint32 succeeded = 0;
    uint32 failed = 0;
    bool botLimitExceeded = false;

    for (Player* const bot : GetBridgeVisibleBots(requester))
    {
        if (!bot || bot->GetGroup() != requesterGroup)
            continue;

        if (matched >= kGroupOrderMaxMatchedBots)
        {
            botLimitExceeded = true;
            break;
        }

        ++matched;
        bool const applied = ApplyNativeBotReset(requester, bot, operation);
        if (applied)
            ++succeeded;
        else
            ++failed;

        SendBotResetItem(
            requester,
            replyType,
            requestToken,
            operation,
            bot->GetName(),
            applied);
    }

    std::string reason = "OK";
    if (botLimitExceeded)
        reason = "BOT_LIMIT";
    else if (matched == 0)
        reason = "NO_BOTS";
    else if (failed > 0 && succeeded > 0)
        reason = "PARTIAL";
    else if (failed > 0)
        reason = "FAILED";

    SendBotResetAck(
        requester,
        replyType,
        requestToken,
        scope,
        operation,
        matched,
        succeeded,
        failed,
        reason);
}
// MB_BOT_RESET_V1_END

// MB_FLEE_ORDER_V1_BEGIN
bool ApplyNativeFleeOrder(Player* requester, Player* bot)
{
    if (!requester || !bot || !requester->GetSession() || !bot->GetSession() ||
        !requester->IsInWorld() || !bot->IsInWorld())
    {
        return false;
    }

    PlayerbotAI* const botAI = GetBotAI(bot);
    if (!botAI || !botAI->GetSecurity() ||
        !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
    {
        return false;
    }

    // The native shortcut changes strategies and returns true even for an out-of-range master.
    Player* const master = botAI->GetMaster();
    if (!master || !master->IsInWorld() || master->IsBeingTeleported() || bot->IsBeingTeleported() ||
        bot->GetMap() != master->GetMap() || bot->GetDistance(master) > sPlayerbotAIConfig.SightDistance)
        return false;

    SetPlayerbotFeedbackRoute(botAI, requester, true);
    bool const executed = botAI->DoSpecificAction(
        "flee chat shortcut",
        Event("flee chat shortcut", "", requester),
        true);
    SetPlayerbotFeedbackRoute(botAI, requester, false);
    if (executed)
        EndSupersededTravel(botAI);
    return executed;
}

void SendFleeOrderAck(
    Player* requester,
    ChatMsg replyType,
    std::string const& requestToken,
    std::string const& audience,
    uint32 matched,
    uint32 succeeded,
    uint32 failed,
    std::string const& reason)
{
    std::ostringstream payload;
    payload << requestToken
        << kFieldSeparator << audience
        << kFieldSeparator << matched
        << kFieldSeparator << succeeded
        << kFieldSeparator << failed
        << kFieldSeparator << UrlEncodeField(reason);

    SendAddonPacket(requester, replyType, "FLEE_ORDER_ACK", payload.str());
}

// MB_FLEE_ROLE_NAMES_AUTHORITATIVE_V1_BEGIN
bool SendFleeOrderItem(
    Player* requester,
    ChatMsg replyType,
    std::string const& requestToken,
    std::string const& audience,
    std::string const& botName,
    bool applied)
{
    std::ostringstream payload;
    payload << requestToken
        << kFieldSeparator << audience
        << kFieldSeparator << UrlEncodeField(botName)
        << kFieldSeparator << (applied ? "OK" : "ERR");

    return SendStateAddonPacket(requester, replyType, "FLEE_ORDER_ITEM", payload.str());
}
// MB_FLEE_ROLE_NAMES_AUTHORITATIVE_V1_END

void RunFleeOrderCommand(
    Player* requester,
    ChatMsg replyType,
    std::string const& requestToken,
    std::string const& audienceValue,
    std::string const& targetName)
{
    std::string const audience = ToUpper(Trim(audienceValue));

    if (audience == "TARGET")
    {
        PlayerbotMgr* const mgr = requester ? sPlayerbotsMgr.GetPlayerbotMgr(requester) : nullptr;
        if (!mgr)
        {
            SendFleeOrderAck(requester, replyType, requestToken, audience, 0, 0, 0, "FAILED");
            return;
        }

        ObjectGuid targetGuid;
        CharacterCacheEntry const* target = nullptr;
        if (!ResolveBotLifecycleTargetByName(requester, targetName, targetGuid, target))
        {
            SendFleeOrderAck(requester, replyType, requestToken, audience, 0, 0, 0, "NOT_ALLOWED");
            return;
        }

        Player* const bot = mgr->GetPlayerBot(targetGuid);
        if (!bot)
        {
            SendFleeOrderAck(requester, replyType, requestToken, audience, 0, 0, 0, "NOT_CONTROLLED");
            return;
        }

        bool const applied = ApplyNativeFleeOrder(requester, bot);
        SendFleeOrderAck(
            requester,
            replyType,
            requestToken,
            audience,
            1,
            applied ? 1 : 0,
            applied ? 0 : 1,
            applied ? "OK" : "FAILED");
        return;
    }

    Group* const requesterGroup = requester ? requester->GetGroup() : nullptr;
    if (!requesterGroup)
    {
        SendFleeOrderAck(requester, replyType, requestToken, audience, 0, 0, 0, "NO_GROUP");
        return;
    }

    uint32 matched = 0;
    uint32 succeeded = 0;
    uint32 failed = 0;
    bool botLimitExceeded = false;

    for (Player* const bot : GetBridgeVisibleBots(requester))
    {
        if (!bot || bot->GetGroup() != requesterGroup)
            continue;

        PlayerbotAI* const botAI = GetBotAI(bot);
        if (!BotMatchesAttackAudience(botAI, bot, audience))
            continue;

        if (matched >= kGroupOrderMaxMatchedBots)
        {
            botLimitExceeded = true;
            break;
        }

        ++matched;
        bool const applied = ApplyNativeFleeOrder(requester, bot);
        if (applied)
            ++succeeded;
        else
            ++failed;

        if (audience != "ALL")
            SendFleeOrderItem(
                requester,
                replyType,
                requestToken,
                audience,
                bot->GetName(),
                applied);
    }

    std::string reason = "OK";
    if (botLimitExceeded)
        reason = "BOT_LIMIT";
    else if (matched == 0)
        reason = "NO_BOTS";
    else if (failed > 0 && succeeded > 0)
        reason = "PARTIAL";
    else if (failed > 0)
        reason = "FAILED";

    SendFleeOrderAck(
        requester,
        replyType,
        requestToken,
        audience,
        matched,
        succeeded,
        failed,
        reason);
}
// MB_FLEE_ORDER_V1_END

void PrimeEquipEventBaseline(Player* requester, Player* bot);

std::string BuildRosterPayload(Player* player)
{
    std::ostringstream out;
    bool first = true;

    for (Player* const bot : GetBridgeVisibleBots(player))
    {
        PrimeEquipEventBaseline(player, bot);
        if (!first)
            out << ';';
        first = false;

        out << bot->GetName() << ',' << static_cast<uint32>(bot->getClass()) << ',' << static_cast<uint32>(bot->GetLevel())
            << ',' << static_cast<uint32>(bot->GetMapId()) << ',' << (bot->IsAlive() ? '1' : '0') << ','
            << GetPct(bot->GetHealth(), bot->GetMaxHealth()) << ',' << GetPct(bot->GetPower(POWER_MANA), bot->GetMaxPower(POWER_MANA));
    }

    return out.str();
}

void SendDetailPackets(Player* player, ChatMsg replyType)
{
    bool sent = false;

    for (Player* const bot : GetBridgeVisibleBots(player))
    {
        std::string const payload = BuildBotDetailPayload(bot);
        if (payload.empty())
            continue;

        SendAddonPacket(player, replyType, "DETAIL", payload);

        std::string const professionPayload = BuildBotProfessionPayload(bot);
        if (!professionPayload.empty())
            SendAddonPacket(player, replyType, "PROFESSION", professionPayload);

        sent = true;
    }

    if (!sent)
        SendAddonPacket(player, replyType, "DETAILS", "");
}

std::string BuildDetailPayload(Player* player, std::string const& botName)
{
    Player* const bot = FindBotByName(player, botName);
    if (!bot)
        return "";

    return BuildBotDetailPayload(bot);
}

std::string BuildProfessionPayload(Player* player, std::string const& botName)
{
    Player* const bot = FindBotByName(player, botName);
    if (!bot)
        return "";

    return BuildBotProfessionPayload(bot);
}

void SendProfessionPackets(Player* player, ChatMsg replyType)
{
    bool sent = false;
    for (Player* const bot : GetBridgeVisibleBots(player))
    {
        std::string const payload = BuildBotProfessionPayload(bot);
        if (payload.empty())
            continue;

        SendAddonPacket(player, replyType, "PROFESSION", payload);
        sent = true;
    }

    if (!sent)
        SendAddonPacket(player, replyType, "PROFESSIONS", "");
}

std::string BuildPvpStatsPayload(Player* player, std::string const& botName)
{
    Player* const bot = FindBotByName(player, botName);
    if (!bot)
        return "";

    return BuildPvpStatsPayload(bot);
}

void SendPvpStatsPackets(Player* player, ChatMsg replyType)
{
    for (Player* const bot : GetBridgeVisibleBots(player))
    {
        std::string const payload = BuildPvpStatsPayload(bot);
        if (!payload.empty())
            SendAddonPacket(player, replyType, "PVP_STATS", payload);
    }
}

std::string BuildStatePayload(Player* player, std::string const& botName)
{
    Player* const bot = FindBotByName(player, botName);
    if (!bot)
        return Trim(botName) + std::string(1, kFieldSeparator) + kFieldSeparator;

    PlayerbotAI* const botAI = sPlayerbotsMgr.GetPlayerbotAI(bot);
    if (!botAI)
        return bot->GetName() + std::string(1, kFieldSeparator) + kFieldSeparator;

    std::ostringstream out;
    out << bot->GetName() << kFieldSeparator << JoinStrategies(botAI->GetStrategies(BOT_STATE_COMBAT)) << kFieldSeparator
        << JoinStrategies(botAI->GetStrategies(BOT_STATE_NON_COMBAT));
    return out.str();
}

void SendStateAbort(Player* player, ChatMsg replyType, std::string const& token, std::string const& botName, std::string const& reason)
{
    std::ostringstream payload;
    payload << token << kFieldSeparator << UrlEncodeField(botName) << kFieldSeparator << UrlEncodeField(reason);
    if (SendStateAddonPacket(player, replyType, "STATE_ABORT", payload.str()))
        return;

    std::ostringstream fallbackPayload;
    fallbackPayload << token << kFieldSeparator << kFieldSeparator << UrlEncodeField(reason);
    if (SendStateAddonPacket(player, replyType, "STATE_ABORT", fallbackPayload.str()))
        return;

    std::ostringstream minimalPayload;
    minimalPayload << token << kFieldSeparator << kFieldSeparator << "ABORT_TOO_LONG";
    SendStateAddonPacket(player, replyType, "STATE_ABORT", minimalPayload.str());
}

bool AppendStateFramePacket(
    std::vector<std::pair<std::string, std::string>>& packets,
    std::string const& opcode,
    std::string const& payload,
    std::string& reason)
{
    if (!IsAddonPacketWithinBudget(opcode, payload))
    {
        reason = "PACKET_TOO_LONG";
        return false;
    }

    packets.emplace_back(opcode, payload);
    return true;
}

bool AppendStateFramesForBot(
    std::vector<std::pair<std::string, std::string>>& packets,
    std::string const& token,
    Player* bot,
    std::string& reason)
{
    if (!bot)
    {
        reason = "NO_BOT";
        return false;
    }

    PlayerbotAI* const botAI = sPlayerbotsMgr.GetPlayerbotAI(bot);
    std::vector<std::string> combatStrategies;
    std::vector<std::string> nonCombatStrategies;
    if (botAI)
    {
        combatStrategies = botAI->GetStrategies(BOT_STATE_COMBAT);
        nonCombatStrategies = botAI->GetStrategies(BOT_STATE_NON_COMBAT);
    }

    if (combatStrategies.size() > kMaxStateStrategiesPerScope || nonCombatStrategies.size() > kMaxStateStrategiesPerScope)
    {
        reason = "TOO_MANY_STRATEGIES";
        return false;
    }

    std::string const encodedBotName = UrlEncodeField(bot->GetName());
    std::ostringstream beginPayload;
    beginPayload << token << kFieldSeparator << encodedBotName << kFieldSeparator << combatStrategies.size() << kFieldSeparator
        << nonCombatStrategies.size();
    if (!AppendStateFramePacket(packets, "STATE_BEGIN", beginPayload.str(), reason))
        return false;

    for (std::size_t index = 0; index < combatStrategies.size(); ++index)
    {
        std::ostringstream itemPayload;
        itemPayload << token << kFieldSeparator << encodedBotName << kFieldSeparator << 'C' << kFieldSeparator << (index + 1)
            << kFieldSeparator << UrlEncodeField(combatStrategies[index]);
        if (!AppendStateFramePacket(packets, "STATE_ITEM", itemPayload.str(), reason))
            return false;
    }

    for (std::size_t index = 0; index < nonCombatStrategies.size(); ++index)
    {
        std::ostringstream itemPayload;
        itemPayload << token << kFieldSeparator << encodedBotName << kFieldSeparator << 'N' << kFieldSeparator << (index + 1)
            << kFieldSeparator << UrlEncodeField(nonCombatStrategies[index]);
        if (!AppendStateFramePacket(packets, "STATE_ITEM", itemPayload.str(), reason))
            return false;
    }

    std::ostringstream endPayload;
    endPayload << token << kFieldSeparator << encodedBotName << kFieldSeparator << combatStrategies.size() << kFieldSeparator
        << nonCombatStrategies.size();
    return AppendStateFramePacket(packets, "STATE_END", endPayload.str(), reason);
}

bool SendPreparedStatePackets(
    Player* player,
    ChatMsg replyType,
    std::vector<std::pair<std::string, std::string>> const& packets)
{
    for (auto const& packet : packets)
        if (!SendStateAddonPacket(player, replyType, packet.first, packet.second))
            return false;

    return true;
}

void SendFramedStatePacket(Player* player, ChatMsg replyType, std::string const& botName, std::string const& token)
{
    Player* const bot = FindBotByName(player, botName);
    if (!bot)
    {
        SendStateAbort(player, replyType, token, botName, "NO_BOT");
        return;
    }

    std::vector<std::pair<std::string, std::string>> packets;
    std::string reason;
    if (!AppendStateFramesForBot(packets, token, bot, reason))
    {
        SendStateAbort(player, replyType, token, bot->GetName(), reason);
        return;
    }

    if (!SendPreparedStatePackets(player, replyType, packets))
        SendStateAbort(player, replyType, token, bot->GetName(), "SEND_FAILED");
}

void SendSelfStrategyStatePacket(Player* player, ChatMsg replyType, std::string const& token)
{
    if (!player || !player->GetSession())
    {
        if (player)
            SendStateAbort(player, replyType, token, player->GetName(), "NO_SESSION");
        return;
    }

    if (!IsSelfBot(player))
    {
        SendStateAbort(player, replyType, token, player->GetName(), "NOT_SELF_BOT");
        return;
    }

    if (!GET_PLAYERBOT_AI(player))
    {
        SendStateAbort(player, replyType, token, player->GetName(), "NO_AI");
        return;
    }

    std::vector<std::pair<std::string, std::string>> packets;
    std::string reason;
    if (!AppendStateFramesForBot(packets, token, player, reason))
    {
        SendStateAbort(player, replyType, token, player->GetName(), reason);
        return;
    }

    if (!SendPreparedStatePackets(player, replyType, packets))
        SendStateAbort(player, replyType, token, player->GetName(), "SEND_FAILED");
}
void SendFramedStatePackets(Player* player, ChatMsg replyType, std::string const& token)
{
    std::vector<Player*> const bots = GetBridgeVisibleBots(player);
    if (bots.size() > kMaxStateBots)
    {
        SendStateAbort(player, replyType, token, "", "TOO_MANY_BOTS");
        return;
    }

    std::vector<std::pair<std::string, std::string>> packets;
    std::string reason;
    std::ostringstream beginPayload;
    beginPayload << token << kFieldSeparator << bots.size();
    if (!AppendStateFramePacket(packets, "STATES_BEGIN", beginPayload.str(), reason))
    {
        SendStateAbort(player, replyType, token, "", reason);
        return;
    }

    for (Player* const bot : bots)
    {
        if (!AppendStateFramesForBot(packets, token, bot, reason))
        {
            SendStateAbort(player, replyType, token, bot ? bot->GetName() : "", reason);
            return;
        }
    }

    std::ostringstream endPayload;
    endPayload << token << kFieldSeparator << bots.size();
    if (!AppendStateFramePacket(packets, "STATES_END", endPayload.str(), reason))
    {
        SendStateAbort(player, replyType, token, "", reason);
        return;
    }

    if (!SendPreparedStatePackets(player, replyType, packets))
        SendStateAbort(player, replyType, token, "", "SEND_FAILED");
}

void SendStatePackets(Player* player, ChatMsg replyType)
{
    bool sent = false;
    bool stateTooLong = false;
    for (Player* const bot : GetBridgeVisibleBots(player))
    {
        PlayerbotAI* const botAI = sPlayerbotsMgr.GetPlayerbotAI(bot);
        std::string combatStrategies;
        std::string nonCombatStrategies;

        if (botAI)
        {
            combatStrategies = JoinStrategies(botAI->GetStrategies(BOT_STATE_COMBAT));
            nonCombatStrategies = JoinStrategies(botAI->GetStrategies(BOT_STATE_NON_COMBAT));
        }

        std::ostringstream out;
        out << bot->GetName() << kFieldSeparator << combatStrategies << kFieldSeparator << nonCombatStrategies;
        if (!SendStateAddonPacket(player, replyType, "STATE", out.str()))
            stateTooLong = true;
        sent = true;
    }

    if (!sent)
        SendAddonPacket(player, replyType, "STATES", "");
    else if (stateTooLong)
        SendProtocolError(player, replyType, "GET", "STATES", "", "STATE_TOO_LONG");
}

std::string BuildStatsPayload(Player* player, std::string const& botName)
{
    Player* const bot = FindBotByName(player, botName);
    if (!bot)
        return "";

    return BuildStatsPayload(bot);
}

void SendStatsPackets(Player* player, ChatMsg replyType)
{
    for (Player* const bot : GetBridgeVisibleBots(player))
    {
        std::string const payload = BuildStatsPayload(bot);
        if (!payload.empty())
            SendAddonPacket(player, replyType, "STATS", payload);
    }
}

// MB_ISSUE33_SELF_BOT_V1_BEGIN
using SelfBotRateClock = std::chrono::steady_clock;
std::map<uint32, std::deque<SelfBotRateClock::time_point>> gSelfBotRequestRateStates;

bool ConsumeSelfBotRequestRateLimit(Player* requester)
{
    if (!requester)
        return false;

    SelfBotRateClock::time_point const now = SelfBotRateClock::now();
    uint32 const requesterKey = requester->GetGUID().GetCounter();

    auto pruneQueue = [now](std::deque<SelfBotRateClock::time_point>& attempts)
    {
        while (!attempts.empty() && now - attempts.front() >= kSelfBotRateWindow)
            attempts.pop_front();
    };

    auto it = gSelfBotRequestRateStates.find(requesterKey);
    if (it == gSelfBotRequestRateStates.end())
    {
        if (gSelfBotRequestRateStates.size() >= kSelfBotMaxRequesterStates)
        {
            for (auto stateIt = gSelfBotRequestRateStates.begin();
                 stateIt != gSelfBotRequestRateStates.end();)
            {
                pruneQueue(stateIt->second);
                if (stateIt->second.empty())
                    stateIt = gSelfBotRequestRateStates.erase(stateIt);
                else
                    ++stateIt;
            }
        }

        if (gSelfBotRequestRateStates.size() >= kSelfBotMaxRequesterStates)
            return false;

        it = gSelfBotRequestRateStates.emplace(
            requesterKey, std::deque<SelfBotRateClock::time_point>()).first;
    }

    std::deque<SelfBotRateClock::time_point>& attempts = it->second;
    pruneQueue(attempts);
    if (attempts.size() >= kSelfBotRateLimit)
        return false;

    attempts.push_back(now);
    return true;
}

std::map<uint32, SelfBotRateClock::time_point> gSelfBotHeavyActionRateStates;

bool ConsumeSelfBotHeavyActionRateLimit(Player* requester)
{
    if (!requester)
        return false;

    SelfBotRateClock::time_point const now = SelfBotRateClock::now();
    uint32 const requesterKey = requester->GetGUID().GetCounter();

    auto existingIt = gSelfBotHeavyActionRateStates.find(requesterKey);
    if (existingIt != gSelfBotHeavyActionRateStates.end())
    {
        if (now - existingIt->second < kSelfBotHeavyActionRateWindow)
            return false;

        gSelfBotHeavyActionRateStates.erase(existingIt);
    }

    if (gSelfBotHeavyActionRateStates.size() >= kSelfBotHeavyActionMaxRequesterStates)
    {
        for (auto stateIt = gSelfBotHeavyActionRateStates.begin();
             stateIt != gSelfBotHeavyActionRateStates.end();)
        {
            if (now - stateIt->second >= kSelfBotHeavyActionRateWindow)
                stateIt = gSelfBotHeavyActionRateStates.erase(stateIt);
            else
                ++stateIt;
        }
    }

    if (gSelfBotHeavyActionRateStates.size() >= kSelfBotHeavyActionMaxRequesterStates)
        return false;

    gSelfBotHeavyActionRateStates[requesterKey] = now;
    return true;
}

void SendSelfBotPacket(
    Player* requester,
    ChatMsg replyType,
    std::string const& opcode,
    std::string const& requestToken,
    std::string const& status,
    std::string const& reason)
{
    if (!requester)
        return;

    std::ostringstream out;
    out << requestToken
        << kFieldSeparator << status
        << kFieldSeparator << (IsSelfBot(requester) ? 1 : 0)
        << kFieldSeparator << UrlEncodeField(reason);
    SendAddonPacket(requester, replyType, opcode, out.str());
}

void RunSelfBotCommand(
    Player* requester,
    ChatMsg replyType,
    std::string const& requestToken,
    std::string const& desiredState)
{
    std::string status = "ERR";
    std::string reason = "UNKNOWN";

    if (!requester || !requester->GetSession())
        reason = "NO_SESSION";
    else
    {
        bool const desiredActive = desiredState == "ENABLE";
        bool const currentActive = IsSelfBot(requester);

        if (currentActive == desiredActive)
        {
            status = "OK";
            reason = desiredActive ? "ALREADY_ENABLED" : "ALREADY_DISABLED";
        }
        else if (desiredActive && GET_PLAYERBOT_AI(requester) && !currentActive)
            reason = "AI_STATE_CONFLICT";
        else if (desiredActive && PLAYERBOT_CONFIG(SelfBotLevel, selfBotLevel) == 0)
            reason = "DISABLED";
        else if (desiredActive
                 && PLAYERBOT_CONFIG(SelfBotLevel, selfBotLevel) == 1
                 && !requester->CanBeGameMaster())
            reason = "FORBIDDEN";
        else
        {
            PlayerbotMgr* const mgr = GET_PLAYERBOT_MGR(requester);
            if (!mgr)
                reason = "NO_MANAGER";
            else
            {
                mgr->HandlePlayerbotCommand("self", requester);
                if (IsSelfBot(requester) == desiredActive)
                {
                    status = "OK";
                    reason = "APPLIED";
                }
                else
                    reason = "STATE_MISMATCH";
            }
        }
    }

    SendSelfBotPacket(
        requester,
        replyType,
        "SELF_BOT_RESULT",
        requestToken,
        status,
        reason);
}
// MB_ISSUE33_SELF_BOT_V1_END

// MB_INVENTORY_H1B1A_EQUIP_OBSERVE_V1_BEGIN
// Read-only Playerbots equipment observer. No AzerothCore equip hook is used.
struct EquipObserveItemState
{
    uint64 guidCounter = 0;
    uint32 itemId = 0;
};
struct EquipObserveBotState
{
    std::array<EquipObserveItemState, EQUIPMENT_SLOT_END> slots = {};
    uint32 mapId = 0;
    std::chrono::steady_clock::time_point seenAt = {};
};
std::map<std::pair<uint32, uint32>, EquipObserveBotState> sEquipObserveSnapshots;
std::map<uint32, std::chrono::steady_clock::time_point> sEquipObserveLastRequest;

std::array<EquipObserveItemState, EQUIPMENT_SLOT_END> ReadEquipObserveSlots(PlayerbotAI* botAI)
{
    std::array<EquipObserveItemState, EQUIPMENT_SLOT_END> slots = {};
    if (!botAI)
        return slots;

    // Playerbots native API: inventory and equipped items in one read-only list.
    for (Item* const item : botAI->GetInventoryAndEquippedItems())
    {
        if (!item || item->GetBagSlot() != INVENTORY_SLOT_BAG_0)
            continue;
        uint8 const slot = item->GetSlot();
        if (slot < EQUIPMENT_SLOT_START || slot >= EQUIPMENT_SLOT_END)
            continue;
        slots[slot].guidCounter = static_cast<uint64>(item->GetGUID().GetCounter());
        slots[slot].itemId = item->GetEntry();
    }
    return slots;
}

void SendEquipObserveDone(Player* requester, ChatMsg replyType,
    std::string const& encodedBotName, std::string const& token, char const* status)
{
    if (!requester)
        return;
    SendStateAddonPacket(requester, replyType, "EQUIP_OBSERVE_DONE",
        encodedBotName + std::string(1, kFieldSeparator) + token +
        std::string(1, kFieldSeparator) + status);
}

// Resolve only Players stored in the requester's own Map. FindBotByName
// may inspect remote Players when bots are on another map thread.
Player* FindLocalVisibleEquipmentBot(Player* requester, std::string const& botName)
{
    if (!requester || !requester->IsInWorld())
        return nullptr;

    Map const* const map = requester->GetMap();
    if (!map)
        return nullptr;

    std::string const wanted = Trim(botName);
    if (wanted.empty())
        return nullptr;

    PlayerbotMgr* const mgr = sPlayerbotsMgr.GetPlayerbotMgr(requester);
    for (auto const& reference : map->GetPlayers())
    {
        Player* const candidate = reference.GetSource();
        if (!candidate || candidate == requester || candidate->GetName() != wanted)
            continue;

        // Preserve the visibility rules: owner-managed bots plus random/addclass
        // bots visible through the current group/master relationship.
        bool const managed = mgr && mgr->GetPlayerBot(candidate->GetGUID()) == candidate;
        if (managed || CanExposeRandomHolderBot(requester, candidate))
            return candidate;
    }
    return nullptr;
}

void ObserveBotEquipment(Player* requester, ChatMsg replyType,
    std::string const& botName, std::string const& token)
{
    if (!requester)
        return;

    std::string const encodedName = UrlEncodeField(botName);
    Player* const bot = FindLocalVisibleEquipmentBot(requester, botName);
    if (!bot || !bot->IsInWorld() || bot->IsBeingTeleported())
    {
        SendEquipObserveDone(requester, replyType, encodedName, token, "NO_BOT");
        return;
    }

    PlayerbotAI* const botAI = sPlayerbotsMgr.GetPlayerbotAI(bot);
    if (!botAI || !botAI->GetSecurity() ||
        !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
    {
        SendEquipObserveDone(requester, replyType, encodedName, token, "FORBIDDEN");
        return;
    }

    auto const now = std::chrono::steady_clock::now();
    uint32 const requesterKey = requester->GetGUID().GetCounter();
    auto const previousRequest = sEquipObserveLastRequest.find(requesterKey);
    if (previousRequest != sEquipObserveLastRequest.end() &&
        now - previousRequest->second < std::chrono::milliseconds(1000))
    {
        SendEquipObserveDone(requester, replyType, encodedName, token, "RATE_LIMIT");
        return;
    }
    sEquipObserveLastRequest[requesterKey] = now;

    // Bounded cache with TTL: never retain object pointers across requests.
    if (sEquipObserveSnapshots.size() >= 256)
    {
        for (auto it = sEquipObserveSnapshots.begin(); it != sEquipObserveSnapshots.end();)
        {
            if (now - it->second.seenAt >= std::chrono::seconds(60))
                it = sEquipObserveSnapshots.erase(it);
            else
                ++it;
        }
        if (sEquipObserveSnapshots.size() >= 256)
            sEquipObserveSnapshots.erase(sEquipObserveSnapshots.begin());
    }
    if (sEquipObserveLastRequest.size() >= 512)
    {
        for (auto it = sEquipObserveLastRequest.begin(); it != sEquipObserveLastRequest.end();)
        {
            if (now - it->second >= std::chrono::seconds(60))
                it = sEquipObserveLastRequest.erase(it);
            else
                ++it;
        }
        if (sEquipObserveLastRequest.size() >= 512)
            sEquipObserveLastRequest.erase(sEquipObserveLastRequest.begin());
    }

    auto const current = ReadEquipObserveSlots(botAI);
    auto const key = std::make_pair(requesterKey, bot->GetGUID().GetCounter());
    auto const existing = sEquipObserveSnapshots.find(key);
    if (existing == sEquipObserveSnapshots.end() ||
        existing->second.mapId != bot->GetMapId() ||
        now - existing->second.seenAt >= std::chrono::seconds(60))
    {
        EquipObserveBotState initial;
        initial.slots = current;
        initial.mapId = bot->GetMapId();
        initial.seenAt = now;
        sEquipObserveSnapshots[key] = initial;
        SendEquipObserveDone(requester, replyType, encodedName, token, "BASELINE");
        return;
    }

    EquipObserveBotState& baseline = existing->second;
    // At most six events in one response; untouched slots remain pending for
    // the next observation, preventing a packet burst after a full regear.
    std::size_t emitted = 0;
    for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END && emitted < 6; ++slot)
    {
        EquipObserveItemState const& oldItem = baseline.slots[slot];
        EquipObserveItemState const& newItem = current[slot];
        if (oldItem.guidCounter == newItem.guidCounter && oldItem.itemId == newItem.itemId)
            continue;

        std::ostringstream payload;
        payload << encodedName << kFieldSeparator << token
                << kFieldSeparator << static_cast<uint32>(slot)
                << kFieldSeparator << oldItem.itemId
                << kFieldSeparator << newItem.itemId;
        if (!SendStateAddonPacket(requester, replyType, "EQUIP_OBSERVE_ITEM", payload.str()))
        {
            SendEquipObserveDone(requester, replyType, encodedName, token, "WIRE_LIMIT");
            return;
        }
        baseline.slots[slot] = newItem;
        ++emitted;
    }
    baseline.seenAt = now;
    SendEquipObserveDone(requester, replyType, encodedName, token, "OK");
}
// MB_R7_EVENT_EQUIP_V1_BEGIN
// R8: events are coalesced per owner/bot/slot, then sent from the owner's
// normal PlayerScript update. No Player/Item pointer survives the callback.
std::map<std::pair<uint32, uint32>, EquipObserveBotState> sEquipEventBaselines;
std::mutex sEquipEventMutex;

struct EquipPendingSlot
{
    EquipObserveItemState oldItem;
    EquipObserveItemState newItem;
};
struct EquipPendingBot
{
    uint32 mapId = 0;
    std::map<uint8, EquipPendingSlot> slots;
    std::chrono::steady_clock::time_point firstQueued = {};
    std::chrono::steady_clock::time_point touchedAt = {};
};
std::map<std::pair<uint32, uint32>, EquipPendingBot> sEquipPendingBots;
// A lock-free empty-queue fast path for the high-frequency PlayerScript update.
// Synchronize the hint on *every* queue mutation while the queue mutex is held.
std::atomic<bool> sEquipHasPendingEvents{false};
struct EquipPendingFlagSync
{
    ~EquipPendingFlagSync()
    {
        sEquipHasPendingEvents.store(!sEquipPendingBots.empty(), std::memory_order_release);
    }
};
std::map<uint32, std::chrono::steady_clock::time_point> sEquipLastFlush;
constexpr std::size_t kEquipMaxPendingBotPairs = 256;
constexpr std::size_t kEquipMaxPacketsPerFlush = 6;
constexpr std::chrono::milliseconds kEquipFlushInterval(150);
constexpr std::chrono::seconds kEquipPendingTtl(60);

void PrimeEquipEventBaseline(Player* requester, Player* bot)
{
    if (!requester || !bot || !requester->GetSession() || !requester->IsInWorld())
        return;

    // Pointer equality does not dereference a remote bot. Only use the bot
    // after finding its pointer among the requester's map-local references.
    Map const* const map = requester->GetMap();
    if (!map)
        return;
    bool localBot = false;
    for (auto const& reference : map->GetPlayers())
    {
        if (reference.GetSource() == bot)
        {
            localBot = true;
            break;
        }
    }
    if (!localBot || !bot->IsInWorld() || bot->IsBeingTeleported() ||
        !IsBotMasteredByRequester(requester, bot))
        return;

    PlayerbotAI* const botAI = sPlayerbotsMgr.GetPlayerbotAI(bot);
    if (!botAI || !botAI->GetSecurity() ||
        !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, requester))
        return;

    auto const current = ReadEquipObserveSlots(botAI);
    auto const now = std::chrono::steady_clock::now();
    auto const key = std::make_pair(requester->GetGUID().GetCounter(), bot->GetGUID().GetCounter());
    std::lock_guard<std::mutex> guard(sEquipEventMutex);
    if (sEquipEventBaselines.find(key) == sEquipEventBaselines.end() && sEquipEventBaselines.size() >= 256)
    {
        for (auto it = sEquipEventBaselines.begin(); it != sEquipEventBaselines.end();)
        {
            if (now - it->second.seenAt >= std::chrono::seconds(60))
                it = sEquipEventBaselines.erase(it);
            else
                ++it;
        }
        if (sEquipEventBaselines.size() >= 256)
            sEquipEventBaselines.erase(sEquipEventBaselines.begin());
    }

    EquipObserveBotState& baseline = sEquipEventBaselines[key];
    baseline.slots = current;
    baseline.mapId = bot->GetMapId();
    baseline.seenAt = now;
}

void NotifyEquipEvent(Player* bot, uint8 slot, Item* item)
{
    if (!bot || slot >= EQUIPMENT_SLOT_END || !bot->IsInWorld() || bot->IsBeingTeleported())
        return;

    PlayerbotAI* const botAI = sPlayerbotsMgr.GetPlayerbotAI(bot);
    Player* const masterCandidate = botAI ? botAI->GetMaster() : nullptr;
    if (!masterCandidate || masterCandidate == bot)
        return;

    // This hook executes in the bot's map context. A master pointer from AI
    // may refer to a Player on another map thread: compare addresses only.
    Map const* const map = bot->GetMap();
    if (!map)
        return;
    Player* master = nullptr;
    for (auto const& reference : map->GetPlayers())
    {
        Player* const candidate = reference.GetSource();
        if (candidate == masterCandidate)
        {
            master = candidate;
            break;
        }
    }
    // Never read session, world state or security from a remote master.
    // On a map change, the equipment baseline is reset by the lifecycle hook.
    if (!master || !master->GetSession() || !master->IsInWorld() ||
        master->IsBeingTeleported() ||
        !IsBotMasteredByRequester(master, bot) || !botAI->GetSecurity() ||
        !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, master))
        return;

    EquipObserveItemState const newItem = {
        item ? static_cast<uint64>(item->GetGUID().GetCounter()) : 0,
        item ? item->GetEntry() : 0
    };
    auto const key = std::make_pair(master->GetGUID().GetCounter(), bot->GetGUID().GetCounter());
    uint32 const mapId = bot->GetMapId();
    bool hasBaseline = false;
    {
        std::lock_guard<std::mutex> guard(sEquipEventMutex);
        auto existing = sEquipEventBaselines.find(key);
        hasBaseline = existing != sEquipEventBaselines.end() && existing->second.mapId == mapId;
    }
    if (!hasBaseline)
    {
        // As before: read the full snapshot on the first event. Because it
        // already contains the changed item, its previous ID is unknown.
        PrimeEquipEventBaseline(master, bot);
    }

    auto const now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> guard(sEquipEventMutex);
    EquipPendingFlagSync const pendingSync;
    auto baseline = sEquipEventBaselines.find(key);
    if (baseline == sEquipEventBaselines.end() || baseline->second.mapId != mapId)
        return;
    EquipObserveItemState const oldItem = hasBaseline ? baseline->second.slots[slot] : EquipObserveItemState{};
    auto pending = sEquipPendingBots.find(key);
    if (pending != sEquipPendingBots.end() && pending->second.mapId != mapId)
    {
        sEquipPendingBots.erase(pending);
        pending = sEquipPendingBots.end();
    }
    if (pending == sEquipPendingBots.end() &&
        oldItem.itemId == newItem.itemId && oldItem.guidCounter == newItem.guidCounter)
        return;

    if (pending == sEquipPendingBots.end())
    {
        if (sEquipPendingBots.size() >= kEquipMaxPendingBotPairs)
        {
            for (auto it = sEquipPendingBots.begin(); it != sEquipPendingBots.end();)
            {
                if (now - it->second.touchedAt >= kEquipPendingTtl)
                    it = sEquipPendingBots.erase(it);
                else
                    ++it;
            }
        }
        // Do not grow the queue without a bound. An exceptional over-capacity
        // event can be resynchronized through the next requested roster.
        if (sEquipPendingBots.size() >= kEquipMaxPendingBotPairs)
            return;
        pending = sEquipPendingBots.emplace(key, EquipPendingBot{}).first;
        pending->second.mapId = mapId;
        pending->second.firstQueued = now;
    }
    EquipPendingBot& state = pending->second;
    state.touchedAt = now;
    auto change = state.slots.find(slot);
    if (change == state.slots.end())
        change = state.slots.emplace(slot, EquipPendingSlot{oldItem, newItem}).first;
    else
        change->second.newItem = newItem;

    if (change->second.oldItem.itemId == newItem.itemId &&
        change->second.oldItem.guidCounter == newItem.guidCounter)
        state.slots.erase(change); // E.g. A -> B -> A before the flush.
    if (state.slots.empty())
        sEquipPendingBots.erase(pending);
}

struct EquipSelectedEvent
{
    std::pair<uint32, uint32> key;
    uint32 mapId = 0;
    uint8 slot = 0;
    EquipObserveItemState newItem;
    uint32 oldId = 0;
};

void FlushEquipEvents(Player* master)
{
    if (!master || !master->GetSession() || !master->IsInWorld() || master->IsBeingTeleported())
        return;

    if (!sEquipHasPendingEvents.load(std::memory_order_acquire))
        return;

    uint32 const ownerId = master->GetGUID().GetCounter();
    auto const now = std::chrono::steady_clock::now();
    std::vector<EquipSelectedEvent> selected;
    {
        std::lock_guard<std::mutex> guard(sEquipEventMutex);
        if (sEquipPendingBots.empty())
            return;
        auto last = sEquipLastFlush.find(ownerId);
        if (last != sEquipLastFlush.end() && now - last->second < kEquipFlushInterval)
            return;
        // The queue is ordered by (owner, bot): only inspect this owner's entries.
        for (auto it = sEquipPendingBots.lower_bound({ownerId, 0});
             it != sEquipPendingBots.end() && it->first.first == ownerId; ++it)
        {
            auto const& entry = *it;
            if (now - entry.second.firstQueued < kEquipFlushInterval)
                continue;
            for (auto const& change : entry.second.slots)
            {
                selected.push_back({entry.first, entry.second.mapId, change.first,
                    change.second.newItem, change.second.oldItem.itemId});
                if (selected.size() >= kEquipMaxPacketsPerFlush)
                    break;
            }
            if (selected.size() >= kEquipMaxPacketsPerFlush)
                break;
        }
        if (selected.empty())
            return;
        if (sEquipLastFlush.size() >= 512)
        {
            for (auto it = sEquipLastFlush.begin(); it != sEquipLastFlush.end();)
            {
                if (now - it->second >= kEquipPendingTtl)
                    it = sEquipLastFlush.erase(it);
                else
                    ++it;
            }
        }
        if (sEquipLastFlush.size() < 512 || sEquipLastFlush.count(ownerId) > 0)
            sEquipLastFlush[ownerId] = now;
    }

    // Only dereference Players belonging to the master's own Map instance.
    // GetBridgeVisibleBots may return Players updated by a different map thread.
    // Iterate the map-local references instead; do not retain their pointers.
    Map const* const ownerMap = master->GetMap();
    if (!ownerMap)
        return;
    for (EquipSelectedEvent const& event : selected)
    {
        Player* bot = nullptr;
        for (auto const& reference : ownerMap->GetPlayers())
        {
            Player* const candidate = reference.GetSource();
            if (candidate && candidate->GetGUID().GetCounter() == event.key.second)
            {
                bot = candidate;
                break;
            }
        }
        // The bot is not on the owner's map instance: drop its obsolete pair.
        // Keeping it would repeatedly occupy the first six flush slots and
        // starve reachable bots. Map changes rebuild the equipment baseline.
        if (!bot)
        {
            std::lock_guard<std::mutex> guard(sEquipEventMutex);
            EquipPendingFlagSync const pendingSync;
            sEquipPendingBots.erase(event.key);
            sEquipEventBaselines.erase(event.key);
            continue;
        }
        PlayerbotAI* const botAI = sPlayerbotsMgr.GetPlayerbotAI(bot);
        if (!bot || !bot->IsInWorld() || bot->IsBeingTeleported() ||
            bot->GetMapId() != event.mapId || !botAI ||
            !IsBotMasteredByRequester(master, bot) || !botAI->GetSecurity() ||
            !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, master))
        {
            std::lock_guard<std::mutex> guard(sEquipEventMutex);
            EquipPendingFlagSync const pendingSync;
            sEquipPendingBots.erase(event.key);
            sEquipEventBaselines.erase(event.key);
            continue;
        }
        std::ostringstream payload;
        payload << UrlEncodeField(bot->GetName()) << kFieldSeparator
                << static_cast<uint32>(event.slot) << kFieldSeparator << event.oldId
                << kFieldSeparator << event.newItem.itemId;
        if (!SendStateAddonPacket(master, CHAT_MSG_WHISPER, "EQUIP_CHANGED", payload.str()))
            break; // Keep the pending change for the next owner update.

        // Only now advance the baseline. If a newer callback arrived during
        // the send, retain that pending slot with the just-sent item as its old.
        std::lock_guard<std::mutex> guard(sEquipEventMutex);
        EquipPendingFlagSync const pendingSync;
        auto pending = sEquipPendingBots.find(event.key);
        if (pending == sEquipPendingBots.end() || pending->second.mapId != event.mapId)
            continue;
        auto change = pending->second.slots.find(event.slot);
        if (change == pending->second.slots.end())
            continue;
        auto baseline = sEquipEventBaselines.find(event.key);
        if (baseline != sEquipEventBaselines.end() && baseline->second.mapId == event.mapId)
        {
            baseline->second.slots[event.slot] = event.newItem;
            baseline->second.seenAt = now;
        }
        if (change->second.newItem.itemId == event.newItem.itemId &&
            change->second.newItem.guidCounter == event.newItem.guidCounter)
            pending->second.slots.erase(change);
        else
        {
            change->second.oldItem = event.newItem;
            pending->second.firstQueued = now;
        }
        if (pending->second.slots.empty())
            sEquipPendingBots.erase(pending);
    }
}

void ClearEquipEventState(Player* player)
{
    if (!player)
        return;
    uint32 const id = player->GetGUID().GetCounter();
    std::lock_guard<std::mutex> guard(sEquipEventMutex);
    EquipPendingFlagSync const pendingSync;
    for (auto it = sEquipPendingBots.begin(); it != sEquipPendingBots.end();)
    {
        if (it->first.first == id || it->first.second == id)
            it = sEquipPendingBots.erase(it);
        else
            ++it;
    }
    for (auto it = sEquipEventBaselines.begin(); it != sEquipEventBaselines.end();)
    {
        if (it->first.first == id || it->first.second == id)
            it = sEquipEventBaselines.erase(it);
        else
            ++it;
    }
    sEquipLastFlush.erase(id);
}
// MB_R7_EVENT_EQUIP_V1_END
// MB_INVENTORY_H1B1A_EQUIP_OBSERVE_V1_END

constexpr std::chrono::milliseconds kLootAdviceCooldown{200};
constexpr std::size_t kLootAdviceTokenLimit = 24;
constexpr uint32 kLootAdviceMaxSlot = 255;
constexpr int kLootUnavailable = -1;
constexpr int kLootNoUpgrade = 0;
constexpr int kLootMinUpgrade = 1;
constexpr int kLootMaxUpgrade = 100;

// At most one deadline per active requester. Unrelated groups never share a quota.
std::mutex sLootAdviceMutex;
std::map<ObjectGuid, std::chrono::steady_clock::time_point> sLootAdviceDeadlines;

bool ConsumeLootAdviceBudget(Player* player)
{
    std::lock_guard<std::mutex> guard(sLootAdviceMutex);
    auto const now = std::chrono::steady_clock::now();
    auto& deadline = sLootAdviceDeadlines[player->GetGUID()];
    if (deadline > now)
        return false;
    deadline = now + kLootAdviceCooldown;
    return true;
}

void ClearLootAdviceBudget(Player* player)
{
    if (!player)
        return;
    std::lock_guard<std::mutex> guard(sLootAdviceMutex);
    sLootAdviceDeadlines.erase(player->GetGUID());
}

// Negative means unavailable, zero means no upgrade. Never equip or transfer here.
int LootUpgradeScore(Player* bot, Item* sample, LootItem const& drop)
{
    ItemTemplate const* proto = sample->GetTemplate();
    if (bot->CanUseItem(sample) != EQUIP_ERR_OK)
        return kLootUnavailable;

    ItemPosCountVec storage;
    if (bot->CanStoreNewItem(NULL_BAG, NULL_SLOT, storage, drop.itemid, drop.count) != EQUIP_ERR_OK)
        return kLootUnavailable;

    uint8 const first = bot->FindEquipSlot(proto, NULL_SLOT, true);
    if (first >= EQUIPMENT_SLOT_END)
        return kLootUnavailable;

    uint8 other = NULL_SLOT;
    if (proto->InventoryType == INVTYPE_FINGER)
        other = first == EQUIPMENT_SLOT_FINGER1 ? EQUIPMENT_SLOT_FINGER2 : EQUIPMENT_SLOT_FINGER1;
    else if (proto->InventoryType == INVTYPE_TRINKET)
        other = first == EQUIPMENT_SLOT_TRINKET1 ? EQUIPMENT_SLOT_TRINKET2 : EQUIPMENT_SLOT_TRINKET1;
    else if (bot->CanDualWield() && (proto->InventoryType == INVTYPE_WEAPON ||
        (proto->InventoryType == INVTYPE_2HWEAPON && bot->CanTitanGrip())))
        other = first == EQUIPMENT_SLOT_MAINHAND ? EQUIPMENT_SLOT_OFFHAND : EQUIPMENT_SLOT_MAINHAND;

    // Rings, trinkets and necklaces have no class-specific armor material.
    // CanUseItem and the per-slot CanEquipItem check still apply to them.
    bool const accessory = proto->InventoryType == INVTYPE_FINGER ||
        proto->InventoryType == INVTYPE_TRINKET || proto->InventoryType == INVTYPE_NECK;
    bool const preferred = proto->Class == ITEM_CLASS_WEAPON
        ? sRandomItemMgr.CanEquipWeapon(proto, bot->getClass())
        : accessory || sRandomItemMgr.CanEquipArmor(proto, bot->getClass(), bot->GetLevel());
    StatsWeightCalculator weights(bot);
    weights.SetItemSetBonus(false);
    weights.SetOverflowPenalty(false);
    if (sRandomPlayerbotMgr.IsSpecPvp(bot->GetGUID().GetCounter(), bot->getClass()))
        weights.SetPvpSpec(true);
    float const value = weights.CalculateItem(drop.itemid, drop.randomPropertyId);
    auto worn = [&](uint8 slot) -> float
    {
        Item* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
        if (!item)
            return 0.0f;
        return weights.CalculateItem(item->GetEntry(), item->GetInt32Value(ITEM_FIELD_RANDOM_PROPERTIES_ID));
    };

    float const threshold = PLAYERBOT_CONFIG(EquipUpgradeThreshold, equipUpgradeThreshold);
    int best = kLootUnavailable;
    for (uint8 slot : {first, other})
    {
        uint16 dest = 0;
        if (slot == NULL_SLOT || bot->CanEquipItem(slot, dest, sample, true) != EQUIP_ERR_OK ||
            uint8(dest & 0xFF) != slot)
            continue;
        best = std::max(best, kLootNoUpgrade);
        if (!preferred || !std::isfinite(value) || value <= 0)
            continue;
        float old = worn(slot);
        if (slot == EQUIPMENT_SLOT_MAINHAND && proto->InventoryType == INVTYPE_2HWEAPON && !bot->CanTitanGrip())
            old += worn(EQUIPMENT_SLOT_OFFHAND);
        if (!std::isfinite(old) || value <= old || value <= old * threshold)
            continue;
        float const gain = (value - std::max(old, 0.0f)) / value;
        int const percent = static_cast<int>(kLootMaxUpgrade * gain);
        best = std::max(best, std::clamp(percent, kLootMinUpgrade, kLootMaxUpgrade));
    }
    return best;
}

void SendLootAdvice(Player* player, ChatMsg replyType, std::vector<std::string> const& fields)
{
    if (!player || !player->GetSession() || fields.size() < 2 ||
        fields[1].size() > kLootAdviceTokenLimit || !IsValidRequestToken(fields[1]))
        return;

    // Always close a correlated request. A rejected request has no candidate records.
    auto finishEmpty = [&]()
    {
        SendAddonPacket(player, replyType, "LM_END", fields[1] + "~0");
    };

    uint32 slot = 0, id = 0;
    if (!LootAdviceEnabled() || !player->IsInWorld() || player->IsBeingTeleported() || fields.size() != 4 ||
        !TryParseUint32Field(fields[2], 1, kLootAdviceMaxSlot, slot) ||
        !TryParseUint32Field(fields[3], 1, std::numeric_limits<uint32>::max(), id))
        return finishEmpty();

    Group* group = player->GetGroup();
    if (!group || group->GetLootMethod() != MASTER_LOOT || group->GetMasterLooterGuid() != player->GetGUID() ||
        !player->GetMap())
        return finishEmpty();

    ObjectGuid const guid = player->GetLootGUID();
    WorldObject* source = nullptr;
    Loot* loot = nullptr;
    if (guid.IsCreatureOrVehicle())
    {
        if (Creature* creature = player->GetMap()->GetCreature(guid))
        {
            source = creature;
            loot = &creature->loot;
        }
    }
    else if (guid.IsGameObject())
    {
        if (GameObject* object = player->GetMap()->GetGameObject(guid))
        {
            source = object;
            loot = &object->loot;
        }
    }
    if (!loot || !source)
        return finishEmpty();

    --slot;
    QuestItem* quest = nullptr;
    QuestItem* conditional = nullptr;
    QuestItem* freeItem = nullptr;
    LootItem* drop = loot->LootItemInSlot(slot, player, &quest, &freeItem, &conditional, false);
    if (!drop || drop->itemid != id || !drop->count || drop->is_looted || drop->freeforall ||
        drop->rollWinnerGUID || (!quest && !conditional && !drop->is_blocked))
        return finishEmpty();
    uint32 const rollSlot = quest ? uint32(loot->items.size() + quest->index) : slot;
    for (Roll const* roll : group->GetRolls())
        if (roll && roll->isValid() && roll->getTarget() == loot && roll->itemSlot == rollSlot)
            return finishEmpty();

    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(id);
    if (!proto || (proto->Class != ITEM_CLASS_ARMOR && proto->Class != ITEM_CLASS_WEAPON) ||
        proto->InventoryType == INVTYPE_NON_EQUIP)
        return finishEmpty();

    if (!ConsumeLootAdviceBudget(player))
        return finishEmpty();

    // Ownerless clone skips random generation and player update queues. Use the actual drop for stats.
    std::unique_ptr<Item> sample(Item::CreateItem(id, 1, nullptr, true));
    if (!sample)
        return finishEmpty();
    std::string part = fields[1];
    unsigned count = 0;
    for (auto const& member : group->GetMemberSlots())
    {
        if (member.guid == player->GetGUID())
            continue;
        Player* bot = ObjectAccessor::GetPlayer(*player, member.guid);
        if (!bot || !bot->GetSession() || !bot->IsInWorld() || bot->IsBeingTeleported() ||
            bot->GetMap() != player->GetMap() || bot->GetGroup() != group ||
            !IsBotMasteredByRequester(player, bot))
            continue;

        int const score = !bot->HasPlayerFlag(PLAYER_FLAGS_NO_PLAY_TIME) &&
            group->IsMasterLootCandidate(bot, source) && drop->AllowedForPlayer(bot, loot->sourceWorldObjectGUID)
            ? LootUpgradeScore(bot, sample.get(), *drop) : kLootUnavailable;
        std::string const entry = "~" + bot->GetName() + ":" + std::to_string(score);
        if (!IsAddonPacketWithinBudget("LM_PART", part + entry))
        {
            SendAddonPacket(player, replyType, "LM_PART", part);
            part = fields[1];
        }
        part += entry;
        ++count;
    }
    if (part != fields[1])
        SendAddonPacket(player, replyType, "LM_PART", part);
    SendAddonPacket(player, replyType, "LM_END", fields[1] + "~" + std::to_string(count));
}

// Party gathering alerts use Playerbots nearby objects and core gathering lock data.
constexpr float kGatheringDefaultRange = 60.0f;
constexpr float kGatheringMinRange = 5.0f;
constexpr float kGatheringMaxRange = 100.0f;
constexpr uint32 kGatheringMinIntervalMs = 2000;
constexpr uint32 kGatheringMaxIntervalMs = 60000;
constexpr uint32 kGatheringDefaultExpiryMs = 300000;
constexpr uint32 kGatheringMinExpiryMs = 60000;
constexpr uint32 kGatheringMaxExpiryMs = 3600000;
constexpr std::chrono::milliseconds kGatheringReplyDelay{250};
constexpr std::size_t kGatheringHistoryLimit = 256;
constexpr uint8 kGatheringMining = 1;
constexpr uint8 kGatheringHerbs = 2;
constexpr float kGatheringCoordinateLimit = 100.0f;
constexpr float kGatheringCoordinateTolerance = 0.1f;
constexpr float kGatheringCoordinateScale = 10.0f;
constexpr unsigned kGatheringDirections = 8;
constexpr float kGatheringSector = 2.0f * 3.14159265358979323846f / kGatheringDirections;

struct GatheringAlertSettings
{
    bool Enabled = false;
    float Range = kGatheringDefaultRange;
    uint32 IntervalMs = kGatheringMinIntervalMs;
    uint32 ExpiryMs = kGatheringDefaultExpiryMs;
};

std::mutex gatheringSettingsMutex;
GatheringAlertSettings gatheringSettings;
std::atomic<bool> gatheringEnabled{false};

class GatheringAlertConfig final : public WorldScript
{
public:
    GatheringAlertConfig() : WorldScript("GatheringAlertConfig")
    {
    }

    void OnAfterConfigLoad(bool /*reload*/) override
    {
        GatheringAlertSettings config;
        config.Enabled = sConfigMgr->GetOption<bool>("MultiBotBridge.GatheringAlerts.Enable", false);
        config.Range = std::clamp(
            sConfigMgr->GetOption<float>("MultiBotBridge.GatheringAlerts.Range", config.Range),
            kGatheringMinRange, kGatheringMaxRange);
        config.IntervalMs = std::clamp(
            sConfigMgr->GetOption<uint32>("MultiBotBridge.GatheringAlerts.IntervalMs", config.IntervalMs),
            kGatheringMinIntervalMs, kGatheringMaxIntervalMs);
        config.ExpiryMs = std::clamp(
            sConfigMgr->GetOption<uint32>("MultiBotBridge.GatheringAlerts.ExpiryMs", config.ExpiryMs),
            kGatheringMinExpiryMs, kGatheringMaxExpiryMs);
        std::lock_guard lock(gatheringSettingsMutex);
        gatheringSettings = config;
        gatheringEnabled.store(config.Enabled, std::memory_order_relaxed);
    }
};

using GatheringClock = std::chrono::steady_clock;
struct GatheringReport
{
    GatheringClock::time_point ExpiresAt;
    uint64 LastSeenScan;
};

struct GatheringAlertState : DataMap::Base
{
    uint8 Mask = 0; // bit 0 mining, bit 1 herbalism
    ObjectGuid GroupGuid;
    uint32 MapId = 0;
    uint32 InstanceId = 0;
    GatheringClock::time_point NextCheck{};
    GatheringClock::time_point NextReply{};
    bool ReplyPending = false;
    bool ScanInterrupted = false;
    uint64 ScanId = 0;
    ChatMsg ReplyType = CHAT_MSG_WHISPER;
    std::map<ObjectGuid, GatheringReport> Reported;
};

std::string const gatheringKey = "MultiBotBridge.Gathering";

void FlushGatheringPreferenceReply(Player* player, GatheringAlertState& state, GatheringClock::time_point now)
{
    if (!state.ReplyPending || now < state.NextReply)
        return;

    state.ReplyPending = false;
    state.NextReply = now + kGatheringReplyDelay;
    SendAddonPacket(player, state.ReplyType, "GATHERING_PREFS_ACK",
        gatheringEnabled.load() ? std::to_string(state.Mask) : "OFF");
}

bool SetGatheringPreferences(Player* player, ChatMsg replyType, std::string const& payload)
{
    if (!player || !player->GetSession() || player->GetSession()->IsHeadless())
        return true;

    auto& state = *player->CustomData.GetDefault<GatheringAlertState>(gatheringKey);
    auto const now = GatheringClock::now();
    if (payload.size() != 1 || payload.front() < '0' || payload.front() > '3')
    {
        if (state.ReplyPending || now < state.NextReply)
            return true;
        state.NextReply = now + kGatheringReplyDelay;
        return SendProtocolError(player, replyType, "GATHERING_PREFS_SET", "", "", "BAD_REQUEST");
    }

    // Always apply the latest mask, even when the acknowledgement must wait.
    state.Mask = static_cast<uint8>(payload.front() - '0');
    if (!state.Mask)
        state.ScanInterrupted = true;
    state.ReplyType = replyType;
    state.ReplyPending = true;
    FlushGatheringPreferenceReply(player, state, now);
    return true;
}

bool GatheringCoordinates(GameObject const* object, float& x, float& y)
{
    float const worldX = object->GetPositionX(), worldY = object->GetPositionY();
    x = worldX;
    y = worldY;
    Map2ZoneCoordinates(x, y, object->GetZoneId());
    if (!std::isfinite(x) || !std::isfinite(y) || x < 0.0f || x > kGatheringCoordinateLimit ||
        y < 0.0f || y > kGatheringCoordinateLimit ||
        (x == worldX && y == worldY))
        return false;
    float checkX = x, checkY = y;
    Zone2MapCoordinates(checkX, checkY, object->GetZoneId());
    return std::abs(checkX - worldX) < kGatheringCoordinateTolerance &&
        std::abs(checkY - worldY) < kGatheringCoordinateTolerance;
}

// Spotting differs from gathering: a bot need not be at interaction height yet.
// Use the node's lock requirements rather than LootObject::IsLootPossible, which
// rejects targets more than three yards above or below the bot.
bool CanSpotGatheringNode(Player* bot, GameObject* node, bool mining, bool herbs, SkillType& profession)
{
    if (node->IsHostileTo(bot) || node->HasFlag(GAMEOBJECT_FLAGS, GO_FLAG_NOT_SELECTABLE) ||
        (node->HasFlag(GAMEOBJECT_FLAGS, GO_FLAG_INTERACT_COND) && !node->ActivateToQuest(bot)) ||
        !node->GetGOInfo()->GetLootId())
        return false;

    auto const* lock = sLockStore.LookupEntry(node->GetGOInfo()->GetLockId());
    if (!lock)
        return false;

    for (uint8 i = 0; i < MAX_LOCK_CASE; ++i)
    {
        if (lock->Type[i] != LOCK_KEY_SKILL || !lock->Index[i])
            continue;

        SkillType const skill = SkillByLockType(LockType(lock->Index[i]));
        if (!((herbs && skill == SKILL_HERBALISM) || (mining && skill == SKILL_MINING)) ||
            bot->GetSkillValue(skill) < std::max(1u, lock->Skill[i]))
            continue;

        profession = skill;
        return true;
    }
    return false;
}

void CheckGatheringAlerts(Player* player)
{
    if (!player || !player->GetSession() || player->GetSession()->IsHeadless())
        return;

    auto* prefs = player->CustomData.Get<GatheringAlertState>(gatheringKey);
    if (!prefs)
        return;

    auto& state = *prefs;
    if (!player->IsInWorld() || player->IsBeingTeleported())
    {
        state.ScanInterrupted = true;
        return;
    }
    if (state.ReplyPending)
        FlushGatheringPreferenceReply(player, state, GatheringClock::now());

    bool const active = state.Mask && gatheringEnabled.load(std::memory_order_relaxed);
    if (!active && state.Reported.empty())
        return;

    // Track context even while scans are disabled, without changing either rate limit.
    Group* group = player->GetGroup();
    ObjectGuid const groupGuid = group ? group->GetGUID() : ObjectGuid::Empty;
    if (state.GroupGuid != groupGuid || state.MapId != player->GetMapId() ||
        state.InstanceId != player->GetInstanceId())
    {
        state.Reported.clear();
        state.GroupGuid = groupGuid;
        state.MapId = player->GetMapId();
        state.InstanceId = player->GetInstanceId();
    }
    if (!active || !group || player->IsInCombat() || !player->IsAlive())
    {
        state.ScanInterrupted = true;
        return;
    }

    auto const now = GatheringClock::now();
    if (now < state.NextCheck)
        return;

    GatheringAlertSettings config;
    {
        std::lock_guard lock(gatheringSettingsMutex);
        config = gatheringSettings;
    }
    if (!config.Enabled)
    {
        state.ScanInterrupted = true;
        return;
    }

    // Consecutive sightings survive scheduler delays. A real pause breaks continuity.
    bool const uninterrupted = !state.ScanInterrupted;
    state.ScanInterrupted = false;
    uint64 const previousScan = state.ScanId++;
    state.NextCheck = now + std::chrono::milliseconds(config.IntervalMs);
    auto const expiry = now + std::chrono::milliseconds(config.ExpiryMs);
    SkillType profession = SKILL_NONE;
    PlayerbotMgr* const manager = sPlayerbotsMgr.GetPlayerbotMgr(player);
    GameObject* best = nullptr;
    Player* observer = nullptr;
    float bestDistance = config.Range;
    float bestX = 0, bestY = 0;
    // Scale with group size, resolving only members on this player's map.
    for (auto const& member : group->GetMemberSlots())
    {
        Player* bot = ObjectAccessor::GetPlayer(*player, member.guid);
        if (!bot || bot == player || bot->GetGroup() != group || !bot->IsInWorld() ||
            bot->IsBeingTeleported() || !bot->IsAlive() || bot->IsInCombat() ||
            bot->GetZoneId() != player->GetZoneId() || !player->IsWithinDistInMap(bot, config.Range) ||
            !bot->GetSession() || !bot->GetSession()->IsHeadless())
            continue;

        PlayerbotAI* const ai = sPlayerbotsMgr.GetPlayerbotAI(bot);
        if (!ai || ai->GetBot() != bot || ai->GetMaster() != player)
            continue;

        // Group visibility alone does not grant control. Resolve only this member's GUID.
        bool const personal = manager && manager->GetPlayerBot(member.guid) == bot;
        if (!personal && (sRandomPlayerbotMgr.GetPlayerBot(member.guid) != bot ||
            (!sRandomPlayerbotMgr.IsRandomBot(bot) && !sRandomPlayerbotMgr.IsAddclassBot(bot))))
            continue;
        if (!ai->HasStrategy("gather", BOT_STATE_NON_COMBAT))
            continue;
        bool const herbs = (state.Mask & kGatheringHerbs) && bot->HasSkill(SKILL_HERBALISM);
        bool const mining = (state.Mask & kGatheringMining) && bot->HasSkill(SKILL_MINING) &&
            (bot->HasItemTotemCategory(TC_MINING_PICK) || bot->HasItemTotemCategory(TC_MINING_PICK_OLD));
        if (!herbs && !mining)
            continue;
        auto const& objects = ai->GetAiObjectContext()->GetValue<GuidVector>("nearest game objects")->Get();
        for (ObjectGuid const& guid : objects)
        {
            GameObject* node = ai->GetGameObject(guid);
            if (!node || node->GetGoType() != GAMEOBJECT_TYPE_CHEST || !node->isSpawned() ||
                node->getLootState() != GO_READY || node->GetGoState() != GO_STATE_READY ||
                !bot->IsWithinDistInMap(node, config.Range) || node->GetZoneId() != player->GetZoneId())
                continue;
            float const distance = player->GetExactDist2d(node);
            if (!std::isfinite(distance) || distance > config.Range)
                continue;
            auto const report = state.Reported.find(guid);
            bool const known = report != state.Reported.end();
            if (known && report->second.LastSeenScan == state.ScanId)
                continue;
            bool const closer = !best || distance < bestDistance;
            if (!known && !closer)
                continue;

            // Only a qualified observer can renew a report, even for a node farther than the current best.
            if (!bot->CanSeeOrDetect(node, false, true))
                continue;
            SkillType skill = SKILL_NONE;
            if (!CanSpotGatheringNode(bot, node, mining, herbs, skill))
                continue;
            float x, y;
            if (!GatheringCoordinates(node, x, y))
                continue;

            if (known)
            {
                if (report->second.ExpiresAt > now ||
                    (uninterrupted && report->second.LastSeenScan == previousScan))
                {
                    report->second = {expiry, state.ScanId};
                    continue;
                }
                state.Reported.erase(report);
            }
            if (!closer)
                continue;
            profession = skill;
            best = node;
            observer = bot;
            bestDistance = distance;
            bestX = x;
            bestY = y;
        }
    }
    for (auto it = state.Reported.begin(); it != state.Reported.end();)
        if (it->second.ExpiresAt <= now)
            it = state.Reported.erase(it);
        else
            ++it;

    if (!best || !observer)
        return;

    auto const locale = player->GetSession()->GetSessionDbcLocale();
    auto const* area = sAreaTableStore.LookupEntry(best->GetZoneId());
    if (!area)
        return;
    unsigned const direction = static_cast<unsigned>(
        std::floor(player->GetAngle(best) / kGatheringSector + 0.5f)) % kGatheringDirections;
    // Integer tenths keep coordinates independent of the server locale.
    std::ostringstream fields;
    fields << UrlEncodeField(observer->GetName()) << kFieldSeparator << best->GetEntry()
           << kFieldSeparator << uint32(profession) << kFieldSeparator << std::lround(bestDistance)
           << kFieldSeparator << direction << kFieldSeparator << best->GetZoneId()
           << kFieldSeparator << std::lround(bestX * kGatheringCoordinateScale)
           << kFieldSeparator << std::lround(bestY * kGatheringCoordinateScale);
    auto packet = [&](LocaleConstant lang)
    {
        char const* zone = area->area_name[lang];
        return fields.str() + kFieldSeparator + UrlEncodeField(best->GetNameForLocaleIdx(lang))
            + kFieldSeparator + UrlEncodeField(zone && *zone ? zone : area->area_name[0]);
    };
    auto payload = packet(locale);
    if (!IsAddonPacketWithinBudget("GATHERING_ALERT", payload))
        payload = packet(LOCALE_enUS);
    if (!IsAddonPacketWithinBudget("GATHERING_ALERT", payload))
        return;

    SendAddonPacket(player, CHAT_MSG_WHISPER, "GATHERING_ALERT", payload);
    if (state.Reported.size() >= kGatheringHistoryLimit)
    {
        auto oldest = std::min_element(state.Reported.begin(), state.Reported.end(),
            [](auto const& a, auto const& b)
            {
                return a.second.ExpiresAt < b.second.ExpiresAt;
            });
        state.Reported.erase(oldest);
    }
    state.Reported[best->GetGUID()] = {expiry, state.ScanId};
}

bool HandleBridgeOpcode(Player* player, ChatMsg replyType, std::string const& opcode, std::string const& payload)
{
    std::string const trimmedOpcode = Trim(opcode);
    std::string const normalized = ToUpper(trimmedOpcode);

    if (opcode != trimmedOpcode || !IsValidProtocolName(trimmedOpcode, kMaxOpcodeLength))
        return SendProtocolError(player, replyType, "", "", "", "BAD_OPCODE");

    if (normalized == "GATHERING_PREFS_SET")
        return SetGatheringPreferences(player, replyType, payload);

    if (normalized == "HELLO")
    {
        if (payload != kProtocolVersion)
            return SendProtocolError(player, replyType, normalized, "", "", "BAD_VERSION");

        SendAddonPacket(player, replyType, "HELLO_ACK", std::string(kProtocolVersion) + kFieldSeparator + kBridgeName);
        if (!SendCapabilitiesPackets(player, replyType))
            return SendProtocolError(player, replyType, normalized, "", "", "CAPS_BUILD_FAILED");
        return true;
    }

    if (normalized == "PING")
    {
        if (!IsValidRequestToken(payload))
            return SendProtocolError(player, replyType, normalized, "", "", "BAD_TOKEN");

        SendAddonPacket(player, replyType, "PONG", payload);
        return true;
    }

    if (normalized != "GET" && normalized != "RUN")
        return SendProtocolError(player, replyType, normalized, "", "", "UNKNOWN_OPCODE");

    std::vector<std::string> const fields = SplitFields(payload);
    if (fields.empty())
        return SendProtocolError(player, replyType, normalized, "", "", "EMPTY_REQUEST");

    std::string const rawRequestType = fields[0];
    std::string const requestType = ToUpper(Trim(rawRequestType));
    if (rawRequestType != Trim(rawRequestType) || !IsValidProtocolName(rawRequestType, kMaxRequestTypeLength))
        return SendProtocolError(player, replyType, normalized, "", "", "BAD_REQUEST_TYPE");

    if (normalized == "GET")
    {
        // MB_INVENTORY_H1B1A_GET_EQUIP_OBSERVE_V1_BEGIN
        if (requestType == "EQUIP_OBSERVE")
        {
            std::string const token = GetSafeErrorToken(fields, 2);
            if (fields.size() != 3)
                return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");
            std::string botName;
            if (!TryUrlDecodeField(fields[1], botName, kMaxBotNameLength, false))
                return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT_NAME");
            if (!IsValidRequestToken(fields[2]))
                return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");
            ObserveBotEquipment(player, replyType, botName, fields[2]);
            return true;
        }
        // MB_INVENTORY_H1B1A_GET_EQUIP_OBSERVE_V1_END

        if (requestType == "ROSTER")
        {
            if (fields.size() != 1)
                return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_FIELD_COUNT");

            SendAddonPacket(player, replyType, "ROSTER", BuildRosterPayload(player));
            return true;
        }

        if (requestType == "ALT_ROSTER")
        {
            if (fields.size() != 1)
                return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_FIELD_COUNT");

            if (!ConsumeAltRosterRequestRateLimit(player))
                return SendProtocolError(player, replyType, normalized, requestType, "", "RATE_LIMIT");

            SendAltRosterPackets(player, replyType);
            return true;
        }

        if (requestType == "BOT_TARGET_RESOLVE" || requestType == "BOT_AUTO_RESOLVE")
        {
            std::string const token = GetSafeErrorToken(fields, 2);
            if (fields.size() != 3)
                return SendProtocolError(
                    player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

            std::string targetName;
            if (!TryUrlDecodeField(fields[1], targetName, kMaxBotNameLength, false))
                return SendProtocolError(
                    player, replyType, normalized, requestType, token, "BAD_NAME");

            if (targetName != Trim(targetName))
                return SendProtocolError(
                    player, replyType, normalized, requestType, token, "BAD_NAME");

            if (!IsValidRequestToken(fields[2]))
                return SendProtocolError(
                    player, replyType, normalized, requestType, "", "BAD_TOKEN");

            if (!ConsumeBotLifecycleQueryRateLimit(player))
            {
                SendBotTargetResolvePacket(
                    player, replyType, fields[2],
                    "ERR", "RATE_LIMIT", "", 0, "UNKNOWN");
                return true;
            }

            RunBotTargetResolveRequest(
                player, replyType, targetName, fields[2],
                requestType == "BOT_AUTO_RESOLVE"
                    ? BotLifecycleScope::GroupReconnect
                    : BotLifecycleScope::Standard);
            return true;
        }
        if (requestType == "BOT_LIFECYCLE_STATE")
        {
            std::string const token = GetSafeErrorToken(fields, 2);
            if (fields.size() != 3)
                return SendProtocolError(
                    player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

            uint32 lowGuid = 0;
            if (!TryParseUint32Field(
                    fields[1], 1, std::numeric_limits<uint32>::max(), lowGuid))
            {
                return SendProtocolError(
                    player, replyType, normalized, requestType, token, "BAD_GUID");
            }

            if (!IsValidRequestToken(fields[2]))
                return SendProtocolError(
                    player, replyType, normalized, requestType, "", "BAD_TOKEN");

            if (!ConsumeBotLifecycleQueryRateLimit(player))
                return SendProtocolError(
                    player, replyType, normalized, requestType, token, "RATE_LIMIT");

            SendBotLifecycleStatePacket(
                player, replyType, lowGuid, fields[2]);
            return true;
        }

        if (requestType == "SELF_BOT")
        {
            std::string const token = GetSafeErrorToken(fields, 1);
            if (fields.size() != 2)
                return SendProtocolError(
                    player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

            if (!IsValidRequestToken(fields[1]))
                return SendProtocolError(
                    player, replyType, normalized, requestType, "", "BAD_TOKEN");

            if (!ConsumeSelfBotRequestRateLimit(player))
            {
                SendSelfBotPacket(
                    player, replyType, "SELF_BOT_STATE", fields[1], "ERR", "RATE_LIMIT");
                return true;
            }

            SendSelfBotPacket(
                player, replyType, "SELF_BOT_STATE", fields[1], "OK", "STATE");
            return true;
        }

        if (requestType == "SELF_STRATEGY_STATE")
        {
            std::string const token = GetSafeErrorToken(fields, 1);
            if (fields.size() != 2)
                return SendProtocolError(
                    player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

            if (!IsValidRequestToken(fields[1]))
                return SendProtocolError(
                    player, replyType, normalized, requestType, "", "BAD_TOKEN");

            if (!ConsumeSelfBotRequestRateLimit(player))
            {
                SendStateAbort(player, replyType, fields[1], player ? player->GetName() : "", "RATE_LIMIT");
                return true;
            }

            SendSelfStrategyStatePacket(player, replyType, fields[1]);
            return true;
        }

        if (requestType == "LM_ADVICE")
        {
            SendLootAdvice(player, replyType, fields);
            return true;
        }

        if (requestType == "DETAIL")
        {
            if (fields.size() != 2)
                return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_FIELD_COUNT");

            if (!IsValidCanonicalRawField(fields[1], kMaxBotNameLength, false))
                return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_BOT_NAME");

            SendAddonPacket(player, replyType, "DETAIL", BuildDetailPayload(player, fields[1]));

            std::string const professionPayload = BuildProfessionPayload(player, fields[1]);
            if (!professionPayload.empty())
                SendAddonPacket(player, replyType, "PROFESSION", professionPayload);

            return true;
        }

        if (requestType == "DETAILS")
        {
            if (fields.size() != 1)
                return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_FIELD_COUNT");

            SendDetailPackets(player, replyType);
            return true;
        }

        if (requestType == "PROFESSION")
        {
            if (fields.size() != 2)
                return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_FIELD_COUNT");

            if (!IsValidCanonicalRawField(fields[1], kMaxBotNameLength, false))
                return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_BOT_NAME");

            SendAddonPacket(player, replyType, "PROFESSION", BuildProfessionPayload(player, fields[1]));
            return true;
        }

        if (requestType == "PROFESSIONS")
        {
            if (fields.size() != 1)
                return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_FIELD_COUNT");

            SendProfessionPackets(player, replyType);
            return true;
        }

        if (requestType == "STATE")
        {
            if (fields.size() == 2)
            {
                if (!IsValidCanonicalRawField(fields[1], kMaxBotNameLength, false))
                    return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_BOT_NAME");

                std::string const legacyPayload = BuildStatePayload(player, fields[1]);
                if (!SendStateAddonPacket(player, replyType, "STATE", legacyPayload))
                    return SendProtocolError(player, replyType, normalized, requestType, "", "STATE_TOO_LONG");
                return true;
            }

            std::string const token = GetSafeErrorToken(fields, 2);
            if (fields.size() != 3)
                return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

            std::string botName;
            if (!TryUrlDecodeField(fields[1], botName, kMaxBotNameLength, false))
                return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT_NAME");
            if (!IsValidRequestToken(fields[2]))
                return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");

            SendFramedStatePacket(player, replyType, botName, fields[2]);
            return true;
        }

        if (requestType == "STATES")
        {
            if (fields.size() == 1)
            {
                SendStatePackets(player, replyType);
                return true;
            }

            std::string const token = GetSafeErrorToken(fields, 1);
            if (fields.size() != 2)
                return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");
            if (!IsValidRequestToken(fields[1]))
                return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");

            SendFramedStatePackets(player, replyType, fields[1]);
            return true;
        }

        if (requestType == "FORMATIONS")
        {
            std::string const token = GetSafeErrorToken(fields, 3);
            if (fields.size() != 4)
                return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

            std::string target;
            if (ToUpper(fields[1]) != "GROUP" || !TryUrlDecodeField(fields[2], target, kMaxBotNameLength, true) || !target.empty())
                return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_SCOPE");

            if (!IsValidRequestToken(fields[3]))
                return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");

            if (!ConsumeFormationQueryRateLimit(player))
                return SendProtocolError(player, replyType, normalized, requestType, fields[3], "RATE_LIMIT");

            SendFormationPackets(player, replyType, fields[1], fields[2], fields[3]);
            return true;
        }

        if (requestType == "TALENT_SPEC_LIST_V2")
        {
            std::string const token = GetSafeErrorToken(fields, 2);
            if (fields.size() != 3)
                return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");
            if (!IsValidCanonicalRawField(fields[1], kMaxBotNameLength, false))
                return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT_NAME");
            if (!IsValidRequestToken(fields[2]))
                return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");
            if (!ConsumeTalentSpecMatchRateLimit(player))
                return SendProtocolError(player, replyType, normalized, requestType, fields[2], "RATE_LIMIT");
            SendTalentSpecMatchPackets(player, replyType, fields[1], fields[2]);
            return true;
        }

        if (requestType == "TALENT_SPEC_LIST")
        {
            std::string const token = GetSafeErrorToken(fields, 2);
            if (fields.size() != 3)
                return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

            if (!IsValidCanonicalRawField(fields[1], kMaxBotNameLength, false))
                return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT_NAME");

            if (!IsValidRequestToken(fields[2]))
                return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");

            SendTalentSpecListPackets(player, replyType, fields[1], fields[2]);
            return true;
        }

        if (requestType == "QUESTS")
        {
            std::string const token = GetSafeErrorToken(fields, 3);
            if (fields.size() != 4)
                return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

            std::string const mode = ToUpper(fields[1]);
            if (mode != "INCOMPLETED" && mode != "COMPLETED" && mode != "ALL")
                return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_MODE");

            if (!IsValidCanonicalRawField(fields[2], kMaxBotNameLength, true))
                return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT_NAME");

            if (!IsValidRequestToken(fields[3]))
                return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");

            SendQuestPackets(player, replyType, fields[1], fields[2], fields[3]);
            return true;
        }

        if (requestType == "QUEST_PROGRESS")
        {
            std::string const token = GetSafeErrorToken(fields, 2);

            if (fields.size() != 3 && fields.size() != 4)
                return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

            if (!IsValidCanonicalRawField(fields[1], kMaxBotNameLength, false))
                return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT_NAME");

            if (!IsValidRequestToken(fields[2]))
                return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");

            bool watch = false;
            bool unwatch = false;

            if (fields.size() == 4)
            {
                if (fields[3] == "WATCH")
                    watch = true;
                else if (fields[3] == "UNWATCH")
                    unwatch = true;
                else
                    return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_MODE");
            }

            // Removing an existing subscription must work even when both rate tables are full.
            if (unwatch && TryUnregisterQuestProgressWatch(player, fields[1], fields[2]))
                return true;

            if (!ConsumeQuestProgressRateLimit(player, unwatch))
                return SendProtocolError(player, replyType, normalized, requestType, token, "RATE_LIMIT");

            if (watch && !gQuestProgressPushEnabled)
                return SendProtocolError(player, replyType, normalized, requestType, token, "DISABLED");

            if (unwatch)
                return true;

            SendQuestProgressPackets(player, replyType, fields[1], fields[2], watch);
            return true;
        }

        if (requestType == "GAMEOBJECTS")
        {
            std::string const token = GetSafeErrorToken(fields, 2);
            if (fields.size() != 3)
                return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

            if (!IsValidCanonicalRawField(fields[1], kMaxBotNameLength, true))
                return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT_NAME");

            if (!IsValidRequestToken(fields[2]))
                return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");

            SendGameObjectPackets(player, replyType, fields[1], fields[2]);
            return true;
        }

        if (requestType == "GLYPHS")
        {
            std::string const token = GetSafeErrorToken(fields, 2);
            if (fields.size() != 3)
                return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

            if (!IsValidCanonicalRawField(fields[1], kMaxBotNameLength, false))
                return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT_NAME");

            if (!IsValidRequestToken(fields[2]))
                return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");

            SendGlyphPackets(player, replyType, fields[1], fields[2]);
            return true;
        }

        if (requestType == "PVP_STATS" || requestType == "STATS")
        {
            if (fields.size() != 1 && fields.size() != 2)
                return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_FIELD_COUNT");

            if (fields.size() == 2 && !IsValidCanonicalRawField(fields[1], kMaxBotNameLength, false))
                return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_BOT_NAME");

            std::string const botName = fields.size() == 2 ? fields[1] : "";
            if (requestType == "PVP_STATS")
            {
                if (botName.empty())
                    SendPvpStatsPackets(player, replyType);
                else
                    SendAddonPacket(player, replyType, "PVP_STATS", BuildPvpStatsPayload(player, botName));
            }
            else
            {
                if (botName.empty())
                    SendStatsPackets(player, replyType);
                else
                    SendAddonPacket(player, replyType, "STATS", BuildStatsPayload(player, botName));
            }

            return true;
        }

        if (requestType == "WEAPON_ENCHANT")
        {
            std::string const token = GetSafeErrorToken(fields, 2);
            if (fields.size() != 3)
                return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

            std::string botName;
            if (!TryUrlDecodeField(fields[1], botName, kMaxBotNameLength, false))
                return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT_NAME");

            if (!IsValidRequestToken(fields[2]))
                return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");

            SendWeaponEnchantDebugPacket(player, replyType, botName, fields[2]);
            return true;
        }

        if (requestType == "WARLOCK_STONE_STATE")
        {
            std::string const token = GetSafeErrorToken(fields, 2);
            if (fields.size() != 3)
                return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

            std::string botName;
            if (!TryUrlDecodeField(fields[1], botName, kMaxBotNameLength, false))
                return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT_NAME");

            if (!IsValidRequestToken(fields[2]))
                return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");

            SendWarlockStoneStatePacket(player, replyType, botName, fields[2]);
            return true;
        }

        if (requestType == "INVENTORY" || requestType == "INVENTORY_EXACT" || requestType == "INVENTORY_V2" || requestType == "BUYBACK" || requestType == "BANK" || requestType == "GBANK" ||
            requestType == "SPELLBOOK" || requestType == "BOT_SKILLS" || requestType == "BOT_REPUTATIONS" ||
            requestType == "BOT_EMBLEMS" || requestType == "OUTFITS" || requestType == "OUTFITS_FRAMED" || requestType == "TRAINER")
        {
            std::string const token = GetSafeErrorToken(fields, 2);
            if (fields.size() != 3)
                return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

            if (!IsValidCanonicalRawField(fields[1], kMaxBotNameLength, false))
                return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT_NAME");

            if (!IsValidRequestToken(fields[2]))
                return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");

            if (requestType == "INVENTORY")
                SendInventorySnapshot(player, replyType, fields[1], fields[2]);
            else if (requestType == "INVENTORY_EXACT" || requestType == "INVENTORY_V2")
            {
                if (!ConsumeInventoryExactRateLimit(player))
                {
                    std::string const prefixPayload = fields[1] + std::string(1, kFieldSeparator) + fields[2];
                    SendAddonPacket(player, replyType, "INV_EXACT_BEGIN", prefixPayload);
                    SendAddonPacket(
                        player,
                        replyType,
                        "INV_EXACT_ERROR",
                        prefixPayload + std::string(1, kFieldSeparator) + "RATE_LIMIT");
                    SendAddonPacket(player, replyType, "INV_EXACT_END", prefixPayload);
                    return true;
                }
                SendInventoryExactSnapshot(player, replyType, fields[1], fields[2], requestType == "INVENTORY_V2");
            }
            else if (requestType == "BUYBACK")
                SendVendorBuybackPackets(player, replyType, fields[1], fields[2]);
            else if (requestType == "BANK" || requestType == "GBANK")
            {
                if (!ConsumeBankSnapshotRateLimit(player))
                {
                    std::string const prefixPayload = UrlEncodeField(fields[1]) + std::string(1, kFieldSeparator) + fields[2];
                    if (requestType == "BANK")
                    {
                        SendAddonPacket(player, replyType, "BANK_BEGIN", prefixPayload);
                        SendAddonPacket(player, replyType, "BANK_ERROR", prefixPayload + std::string(1, kFieldSeparator) + "RATE_LIMIT");
                        SendAddonPacket(player, replyType, "BANK_END", prefixPayload);
                    }
                    else
                    {
                        SendAddonPacket(player, replyType, "GBANK_BEGIN", prefixPayload);
                        SendAddonPacket(player, replyType, "GBANK_ERROR", prefixPayload + std::string(1, kFieldSeparator) + "RATE_LIMIT");
                        SendAddonPacket(player, replyType, "GBANK_END", prefixPayload);
                    }
                    return true;
                }

                if (requestType == "BANK")
                    SendBankPackets(player, replyType, fields[1], fields[2]);
                else
                    SendGuildBankPackets(player, replyType, fields[1], fields[2]);
            }
            else if (requestType == "SPELLBOOK")
                SendSpellbookSnapshot(player, replyType, fields[1], fields[2]);
            else if (requestType == "BOT_SKILLS")
                SendBotSkillPackets(player, replyType, fields[1], fields[2]);
            else if (requestType == "BOT_REPUTATIONS")
                SendBotReputationPackets(player, replyType, fields[1], fields[2]);
            else if (requestType == "BOT_EMBLEMS")
                SendBotEmblemPackets(player, replyType, fields[1], fields[2]);
            else if (requestType == "OUTFITS")
                SendOutfitPackets(player, replyType, fields[1], fields[2]);
            else if (requestType == "OUTFITS_FRAMED")
            {
                if (!SendOutfitFramedPackets(player, replyType, fields[1], fields[2]))
                    SendProtocolError(player, replyType, normalized, requestType, fields[2], "FRAME_BUILD_FAILED");
            }
            else
                SendTrainerPackets(player, replyType, fields[1], fields[2]);

            return true;
        }

        if (requestType == "ENCHANT_TRADE")
        {
            std::string const token = GetSafeErrorToken(fields, 2);
            if (fields.size() != 3)
                return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

            if (!IsValidCanonicalRawField(fields[1], kMaxBotNameLength, false))
                return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT_NAME");

            if (!IsValidRequestToken(fields[2]))
                return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");

            SendEnchantTradePackets(player, replyType, fields[1], fields[2]);
            return true;
        }

        if (requestType == "PROFESSION_RECIPES")
        {
            std::string const token = GetSafeErrorToken(fields, 3);
            if (fields.size() != 4)
                return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

            if (!IsValidCanonicalRawField(fields[1], kMaxBotNameLength, false))
                return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT_NAME");

            uint32 skillId = 0;
            if (!TryParseUint32Field(fields[2], 1, std::numeric_limits<uint32>::max(), skillId))
                return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_NUMBER");

            if (!IsValidRequestToken(fields[3]))
                return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");

            SendProfessionRecipePackets(player, replyType, fields[1], fields[2], fields[3]);
            return true;
        }

        return SendProtocolError(player, replyType, normalized, requestType, "", "UNKNOWN_GET");
    }

    if (requestType == "BOT_CONNECT"
        || requestType == "BOT_AUTO_CONNECT"
        || requestType == "BOT_DISCONNECT"
        || requestType == "BOT_DISCONNECT_GROUP")
    {
        std::string const token = GetSafeErrorToken(fields, 2);
        if (fields.size() != 3)
            return SendProtocolError(
                player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

        uint32 lowGuid = 0;
        if (!TryParseUint32Field(
                fields[1], 1, std::numeric_limits<uint32>::max(), lowGuid))
        {
            return SendProtocolError(
                player, replyType, normalized, requestType, token, "BAD_GUID");
        }

        if (!IsValidRequestToken(fields[2]))
            return SendProtocolError(
                player, replyType, normalized, requestType, "", "BAD_TOKEN");

        bool const autoReconnect = requestType == "BOT_AUTO_CONNECT";
        std::string const action =
            (requestType == "BOT_CONNECT" || autoReconnect)
                ? "CONNECT"
                : (requestType == "BOT_DISCONNECT_GROUP"
                    ? "DISCONNECT_GROUP"
                    : "DISCONNECT");

        if (!ConsumeBotLifecycleMutationRateLimit(player))
        {
            SendBotLifecycleResultPacket(
                player, replyType, fields[2], lowGuid, "",
                action, "ERR", "RATE_LIMIT");
            return true;
        }

        if (!RegisterBotLifecycleMutationToken(player, fields[2]))
        {
            SendBotLifecycleResultPacket(
                player, replyType, fields[2], lowGuid, "",
                action, "ERR", "REPLAY");
            return true;
        }

        if (action == "CONNECT")
            RunBotLifecycleConnect(
                player, replyType, lowGuid, fields[2],
                autoReconnect ? BotLifecycleScope::GroupReconnect : BotLifecycleScope::Standard);
        else if (requestType == "BOT_DISCONNECT_GROUP")
            RunBotLifecycleDisconnectGroup(
                player, replyType, lowGuid, fields[2]);
        else
            RunBotLifecycleDisconnect(
                player, replyType, lowGuid, fields[2]);

        return true;
    }

    if (requestType == "CREATOR_ADDCLASS")
    {
        std::string const token = GetSafeErrorToken(fields, 1);
        if (fields.size() != 4)
            return SendProtocolError(
                player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

        if (!IsValidRequestToken(fields[1]))
            return SendProtocolError(
                player, replyType, normalized, requestType, "", "BAD_TOKEN");

        std::string const className = ToLower(Trim(fields[2]));
        if (fields[2] != className
            || (className != "warrior"
                && className != "paladin"
                && className != "hunter"
                && className != "rogue"
                && className != "priest"
                && className != "shaman"
                && className != "mage"
                && className != "warlock"
                && className != "druid"
                && className != "dk"))
        {
            return SendProtocolError(
                player, replyType, normalized, requestType, token, "BAD_CLASS");
        }

        std::string const gender = ToLower(Trim(fields[3]));
        if (fields[3] != gender
            || (gender != "random" && gender != "male" && gender != "female"))
        {
            return SendProtocolError(
                player, replyType, normalized, requestType, token, "BAD_GENDER");
        }

        if (!ConsumeBotLifecycleMutationRateLimit(player))
        {
            SendCreatorAddClassResultPacket(
                player, replyType, fields[1], className, gender,
                "ERR", "RATE_LIMIT");
            return true;
        }

        if (!RegisterBotLifecycleMutationToken(player, fields[1]))
        {
            SendCreatorAddClassResultPacket(
                player, replyType, fields[1], className, gender,
                "ERR", "REPLAY");
            return true;
        }

        RunCreatorAddClassCommand(
            player, replyType, fields[1], className, gender);
        return true;
    }
    if (requestType == "CREATOR_INIT_AUTO")
    {
        std::string const token = GetSafeErrorToken(fields, 1);
        if (fields.size() != 4)
            return SendProtocolError(
                player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

        if (!IsValidRequestToken(fields[1]))
            return SendProtocolError(
                player, replyType, normalized, requestType, token, "BAD_TOKEN");

        std::string const mode = ToUpper(Trim(fields[2]));
        if (fields[2] != mode || (mode != "TARGET" && mode != "GROUP"))
            return SendProtocolError(
                player, replyType, normalized, requestType, token, "BAD_MODE");

        std::string targetName;
        if (mode == "TARGET")
        {
            if (!TryUrlDecodeField(fields[3], targetName, kMaxBotNameLength, false)
                || targetName != Trim(targetName))
            {
                return SendProtocolError(
                    player, replyType, normalized, requestType, token, "BAD_TARGET");
            }
        }
        else if (!fields[3].empty())
        {
            return SendProtocolError(
                player, replyType, normalized, requestType, token, "BAD_TARGET");
        }

        if (!ConsumeCreatorInitAutoRateLimit(player))
        {
            SendCreatorInitAutoResultPacket(
                player, replyType, fields[1], mode,
                "ERR", "RATE_LIMIT", 0, 0, 0, 0);
            return true;
        }

        if (!RegisterBotLifecycleMutationToken(player, fields[1]))
        {
            SendCreatorInitAutoResultPacket(
                player, replyType, fields[1], mode,
                "ERR", "REPLAY", 0, 0, 0, 0);
            return true;
        }

        if (mode == "TARGET")
            RunCreatorInitAutoTarget(player, replyType, fields[1], targetName);
        else
            RunCreatorInitAutoGroup(player, replyType, fields[1]);

        return true;
    }
    if (requestType == "BOT_RESET")
    {
        std::string const token = GetSafeErrorToken(fields, 1);
        if (fields.size() != 5)
            return SendProtocolError(
                player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

        if (!IsValidRequestToken(fields[1]))
            return SendProtocolError(
                player, replyType, normalized, requestType, "", "BAD_TOKEN");

        std::string const scope = ToUpper(Trim(fields[2]));
        if (fields[2] != scope || (scope != "TARGET" && scope != "GROUP"))
            return SendProtocolError(
                player, replyType, normalized, requestType, token, "BAD_SCOPE");

        std::string const operation = ToUpper(Trim(fields[3]));
        if (fields[3] != operation || (operation != "ACTIONS" && operation != "AI"))
            return SendProtocolError(
                player, replyType, normalized, requestType, token, "BAD_OPERATION");

        std::string targetName;
        if (scope == "TARGET")
        {
            if (!TryUrlDecodeField(fields[4], targetName, kMaxBotNameLength, false) ||
                targetName != Trim(targetName))
            {
                return SendProtocolError(
                    player, replyType, normalized, requestType, token, "BAD_TARGET");
            }
        }
        else if (!fields[4].empty())
        {
            return SendProtocolError(
                player, replyType, normalized, requestType, token, "BAD_TARGET");
        }

        if (!ConsumeGroupOrderRateLimit(player))
        {
            SendBotResetAck(
                player, replyType, fields[1], scope, operation, 0, 0, 0, "RATE_LIMIT");
            return true;
        }

        if (!RegisterGroupOrderToken(player, fields[1]))
        {
            SendBotResetAck(
                player, replyType, fields[1], scope, operation, 0, 0, 0, "REPLAY");
            return true;
        }

        RunBotResetCommand(
            player, replyType, fields[1], scope, operation, targetName);
        return true;
    }

    if (requestType == "FLEE_ORDER")
    {
        std::string const token = GetSafeErrorToken(fields, 1);
        if (fields.size() != 4)
            return SendProtocolError(
                player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

        if (!IsValidRequestToken(fields[1]))
            return SendProtocolError(
                player, replyType, normalized, requestType, "", "BAD_TOKEN");

        std::string const audience = ToUpper(Trim(fields[2]));
        bool const audienceValid =
            audience == "TARGET" || IsAllowedAttackAudience(audience);
        if (fields[2] != audience || !audienceValid)
            return SendProtocolError(
                player, replyType, normalized, requestType, token, "BAD_AUDIENCE");

        std::string targetName;
        if (audience == "TARGET")
        {
            if (!TryUrlDecodeField(fields[3], targetName, kMaxBotNameLength, false) ||
                targetName != Trim(targetName))
            {
                return SendProtocolError(
                    player, replyType, normalized, requestType, token, "BAD_TARGET");
            }
        }
        else if (!fields[3].empty())
        {
            return SendProtocolError(
                player, replyType, normalized, requestType, token, "BAD_TARGET");
        }

        if (!ConsumeGroupOrderRateLimit(player))
        {
            SendFleeOrderAck(
                player, replyType, fields[1], audience, 0, 0, 0, "RATE_LIMIT");
            return true;
        }

        if (!RegisterGroupOrderToken(player, fields[1]))
        {
            SendFleeOrderAck(
                player, replyType, fields[1], audience, 0, 0, 0, "REPLAY");
            return true;
        }

        RunFleeOrderCommand(
            player, replyType, fields[1], audience, targetName);
        return true;
    }

    if (requestType == "BOT_GROUP_LIFECYCLE")
    {
        std::string const token = GetSafeErrorToken(fields, 1);
        if (fields.size() != 3)
            return SendProtocolError(
                player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

        if (!IsValidRequestToken(fields[1]))
            return SendProtocolError(
                player, replyType, normalized, requestType, "", "BAD_TOKEN");

        std::string const action = ToUpper(Trim(fields[2]));
        if (fields[2] != action
            || (action != "CONNECT" && action != "DISCONNECT"))
        {
            return SendProtocolError(
                player, replyType, normalized, requestType, token, "BAD_ACTION");
        }

        if (!ConsumeBotLifecycleMutationRateLimit(player))
        {
            SendBotGroupLifecycleResultPacket(
                player, replyType, fields[1], action,
                "ERR", 0, 0, 0, 0, 0, "RATE_LIMIT");
            return true;
        }

        if (!RegisterBotLifecycleMutationToken(player, fields[1]))
        {
            SendBotGroupLifecycleResultPacket(
                player, replyType, fields[1], action,
                "ERR", 0, 0, 0, 0, 0, "REPLAY");
            return true;
        }

        RunBotGroupLifecycleCommand(
            player, replyType, fields[1], action);
        return true;
    }

    if (requestType == "SELF_BOT")
    {
        std::string const token = GetSafeErrorToken(fields, 1);
        if (fields.size() != 3)
            return SendProtocolError(
                player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

        if (!IsValidRequestToken(fields[1]))
            return SendProtocolError(
                player, replyType, normalized, requestType, "", "BAD_TOKEN");

        std::string const desiredState = ToUpper(Trim(fields[2]));
        if (fields[2] != desiredState
            || (desiredState != "ENABLE" && desiredState != "DISABLE"))
        {
            return SendProtocolError(
                player, replyType, normalized, requestType, token, "BAD_STATE");
        }

        if (!ConsumeSelfBotRequestRateLimit(player))
        {
            SendSelfBotPacket(
                player, replyType, "SELF_BOT_RESULT", fields[1], "ERR", "RATE_LIMIT");
            return true;
        }

        RunSelfBotCommand(player, replyType, fields[1], desiredState);
        return true;
    }

    if (requestType == "AUTOGEAR_INFO" || requestType == "AUTOGEAR_PLAN" || requestType == "AUTOGEAR_APPLY")
        return HandleAutogearRequest(player, replyType, fields);

    if (requestType == "SELF_ACTION")
    {
        std::string const token = GetSafeErrorToken(fields, 1);
        if (fields.size() != 4)
            return SendProtocolError(
                player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

        if (!IsValidRequestToken(fields[1]))
            return SendProtocolError(
                player, replyType, normalized, requestType, token, "BAD_TOKEN");

        if (!IsValidProtocolName(fields[2], kMaxRequestTypeLength))
            return SendProtocolError(
                player, replyType, normalized, requestType, token, "BAD_ACTION");

        if (!IsValidRawField(fields[3], 16, true))
            return SendProtocolError(
                player, replyType, normalized, requestType, token, "BAD_ARGUMENT");

        RunSelfActionCommand(player, replyType, fields[1], fields[2], fields[3]);
        return true;
    }
    if (requestType == "SELF_STRATEGY")
    {
        std::string const token = GetSafeErrorToken(fields, 1);
        if (fields.size() != 4)
            return SendProtocolError(
                player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

        if (!IsValidRequestToken(fields[1]))
            return SendProtocolError(
                player, replyType, normalized, requestType, "", "BAD_TOKEN");

        if (fields[2] != "C" && fields[2] != "N")
            return SendProtocolError(
                player, replyType, normalized, requestType, token, "BAD_STATE");

        if (!IsValidEncodedField(fields[3], kMaxCommandLength, false))
            return SendProtocolError(
                player, replyType, normalized, requestType, token, "BAD_ENCODING");

        RunSelfStrategyMutationCommand(player, replyType, fields[1], fields[2], fields[3]);
        return true;
    }

    if (requestType == "OUTFIT")
    {
        std::string const token = GetSafeErrorToken(fields, 2);
        if (fields.size() != 5)
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

        if (!IsValidCanonicalRawField(fields[1], kMaxBotNameLength, false))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT_NAME");

        if (!IsValidRequestToken(fields[2]))
            return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");

        if (!IsValidEncodedField(fields[3], kMaxCommandLength, false))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_ENCODING");

        if (fields[4] != "0" && fields[4] != "1")
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_PERSIST");

        RunOutfitCommand(player, replyType, fields[1], fields[2], fields[3], fields[4]);
        return true;
    }

    if (requestType == "TRAINER_LEARN")
    {
        std::string const token = GetSafeErrorToken(fields, 2);
        if (fields.size() != 5)
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

        if (!IsValidCanonicalRawField(fields[1], kMaxBotNameLength, false))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT_NAME");

        if (!IsValidRequestToken(fields[2]))
            return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");

        uint32 trainerEntry = 0;
        if (!TryParseUint32Field(fields[3], 1, std::numeric_limits<uint32>::max(), trainerEntry))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_NUMBER");

        uint32 spellId = 0;
        if (ToUpper(fields[4]) != "ALL" && !TryParseUint32Field(fields[4], 1, std::numeric_limits<uint32>::max(), spellId))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_NUMBER");

        RunTrainerLearnCommand(player, replyType, fields[1], fields[2], fields[3], fields[4]);
        return true;
    }

    if (requestType == "ENCHANT_TRADE")
    {
        std::string const token = GetSafeErrorToken(fields, 2);
        if (fields.size() != 4)
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

        if (!IsValidCanonicalRawField(fields[1], kMaxBotNameLength, false))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT_NAME");

        if (!IsValidRequestToken(fields[2]))
            return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");

        uint32 spellId = 0;
        if (!TryParseUint32Field(fields[3], 1, std::numeric_limits<uint32>::max(), spellId))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_NUMBER");

        RunEnchantTradeCommand(player, replyType, fields[1], fields[2], fields[3]);
        return true;
    }

    if (requestType == "CRAFT_RECIPE")
    {
        std::string const token = GetSafeErrorToken(fields, 2);
        if (fields.size() != 6)
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

        if (!IsValidCanonicalRawField(fields[1], kMaxBotNameLength, false))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT_NAME");

        if (!IsValidRequestToken(fields[2]))
            return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");

        uint32 skillId = 0;
        uint32 spellId = 0;
        uint32 itemId = 0;
        if (!TryParseUint32Field(fields[3], 1, std::numeric_limits<uint32>::max(), skillId) ||
            !TryParseUint32Field(fields[4], 1, std::numeric_limits<uint32>::max(), spellId) ||
            !TryParseUint32Field(fields[5], 0, std::numeric_limits<uint32>::max(), itemId))
        {
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_NUMBER");
        }

        RunProfessionRecipeCraftCommand(player, replyType, fields[1], fields[2], fields[3], fields[4], fields[5]);
        return true;
    }


    if (requestType == "CRAFT_RECIPE_TARGET")
    {
        std::string const token = GetSafeErrorToken(fields, 1);
        if (fields.size() != 8)
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

        if (!IsValidRequestToken(fields[1]))
            return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");

        std::string botName;
        if (!TryUrlDecodeField(fields[2], botName, kMaxBotNameLength, false))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT");

        uint32 skillId = 0;
        uint32 spellId = 0;
        uint32 targetBag = 0;
        uint32 targetSlot = 0;
        uint32 targetItemId = 0;
        if (!TryParseUint32Field(fields[3], 1, std::numeric_limits<uint32>::max(), skillId) ||
            !TryParseUint32Field(fields[4], 1, std::numeric_limits<uint32>::max(), spellId) ||
            !TryParseUint32Field(fields[5], 0, 255, targetBag) ||
            !TryParseUint32Field(fields[6], 0, 255, targetSlot) ||
            !TryParseUint32Field(fields[7], 1, std::numeric_limits<uint32>::max(), targetItemId))
        {
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_NUMBER");
        }

        RunProfessionRecipeTargetCommand(
            player, replyType, botName, fields[1],
            skillId, spellId, targetBag, targetSlot, targetItemId
        );
        return true;
    }

    if (requestType == "TALENT_APPLY")
    {
        std::string const token = GetSafeErrorToken(fields, 1);
        if (fields.size() != 4)
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");
        if (!IsValidRequestToken(fields[1]))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_TOKEN");

        std::string botName;
        if (!TryUrlDecodeField(fields[2], botName, kMaxBotNameLength, false))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT");

        std::string const build = Trim(fields[3]);
        if (build.empty() || build.size() > kMaxTalentApplyBuildLength)
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BUILD");

        RunTalentApplyCommand(player, replyType, botName, fields[1], build);
        return true;
    }
    if (requestType == "TALENT_SPEC_APPLY")
    {
        std::string const token = GetSafeErrorToken(fields, 1);
        if (fields.size() != 5)
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");
        if (!IsValidRequestToken(fields[1]))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_TOKEN");

        std::string botName;
        if (!TryUrlDecodeField(fields[2], botName, kMaxBotNameLength, false))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT");

        uint32 slot = 0;
        if (!TryParseUint32Field(fields[3], 1, 2, slot))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_SLOT");

        uint32 specIndex = 0;
        if (!TryParseUint32Field(fields[4], 0, 30, specIndex))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_SPEC");

        RunTalentSpecApplyCommand(player, replyType, botName, fields[1], slot, specIndex);
        return true;
    }

    if (requestType == "GLYPH_EQUIP")
    {
        std::string const token = GetSafeErrorToken(fields, 1);
        if (fields.size() != 9)
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");
        if (!IsValidRequestToken(fields[1]))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_TOKEN");

        std::string botName;
        if (!TryUrlDecodeField(fields[2], botName, kMaxBotNameLength, false))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT");

        std::array<uint32, 6> itemIds = {0, 0, 0, 0, 0, 0};
        for (std::size_t i = 0; i < itemIds.size(); ++i)
        {
            if (!TryParseUint32Field(fields[3 + i], 0, std::numeric_limits<uint32>::max(), itemIds[i]))
                return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_GLYPH");
        }

        RunGlyphEquipCommand(player, replyType, botName, fields[1], itemIds);
        return true;
    }

    if (requestType == "QUEST_ABANDON")
    {
        std::string const token = GetSafeErrorToken(fields, 1);
        if (fields.size() != 3)
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

        if (!IsValidRequestToken(fields[1]))
            return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");

        uint32 questId = 0;
        if (!TryParseUint32Field(fields[2], 1, std::numeric_limits<uint32>::max(), questId))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_NUMBER");

        RunQuestAbandonCommand(player, replyType, fields[1], questId);
        return true;
    }
    if (requestType == "QUEST_ABANDON_TARGET")
    {
        std::string const token = GetSafeErrorToken(fields, 1);
        if (fields.size() != 4)
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

        if (!IsValidRequestToken(fields[1]))
            return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");

        std::string botName;
        if (!TryUrlDecodeField(fields[2], botName, kMaxBotNameLength, false))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT");

        uint32 questId = 0;
        if (!TryParseUint32Field(fields[3], 1, std::numeric_limits<uint32>::max(), questId))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_NUMBER");

        RunQuestAbandonTargetCommand(player, replyType, botName, fields[1], questId);
        return true;
    }
    if (requestType == "GROUP_ROLL")
    {
        std::string const token = GetSafeErrorToken(fields, 1);
        if (fields.size() < 3 || fields.size() > 4)
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

        if (!IsValidRequestToken(fields[1]))
            return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");

        std::string const mode = ToUpper(Trim(fields[2]));
        if (fields[2] != mode || (mode != "NORMAL" && mode != "ITEM"))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_MODE");

        if (mode == "NORMAL")
        {
            if (fields.size() != 3)
                return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

            RunGroupRollCommand(player, replyType, fields[1], fields[2], "");
            return true;
        }

        if (fields.size() != 4)
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

        if (!IsValidEncodedField(fields[3], kMaxGroupRollItemLinkLength, false))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_ENCODING");

        std::string itemLink;
        if (!TryUrlDecodeField(fields[3], itemLink, kMaxGroupRollItemLinkLength, false) ||
            itemLink.find("|Hitem:") == std::string::npos)
        {
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_ITEM");
        }

        RunGroupRollCommand(player, replyType, fields[1], fields[2], fields[3]);
        return true;
    }

    if (requestType == "ITEM_EQUIP")
    {
        std::string const token = GetSafeErrorToken(fields, 2);
        if (fields.size() != 7)
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

        if (!IsValidCanonicalRawField(fields[1], kMaxBotNameLength, false))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT_NAME");

        if (!IsValidRequestToken(fields[2]))
            return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");

        uint32 srcBag = 0;
        uint32 srcSlot = 0;
        uint32 srcItemId = 0;
        uint32 srcCount = 0;
        if (!TryParseUint32Field(fields[3], 0, 255, srcBag) ||
            !TryParseUint32Field(fields[4], 0, 255, srcSlot) ||
            !TryParseUint32Field(fields[5], 1, std::numeric_limits<uint32>::max(), srcItemId) ||
            !TryParseUint32Field(fields[6], 1, kMaxInventoryItemEquipCount, srcCount))
        {
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_NUMBER");
        }

        RunInventoryItemEquipCommand(
            player, replyType, fields[1], fields[2],
            static_cast<uint8>(srcBag), static_cast<uint8>(srcSlot), srcItemId, srcCount);
        return true;
    }

    if (requestType == "ITEM_UNEQUIP")
    {
        std::string const token = GetSafeErrorToken(fields, 2);
        if (fields.size() != 5)
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

        if (!IsValidCanonicalRawField(fields[1], kMaxBotNameLength, false))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT_NAME");

        if (!IsValidRequestToken(fields[2]))
            return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");

        uint32 srcSlot = 0;
        uint32 srcItemId = 0;
        if (!TryParseUint32Field(fields[3], EQUIPMENT_SLOT_START, EQUIPMENT_SLOT_END - 1, srcSlot) ||
            !TryParseUint32Field(fields[4], 1, std::numeric_limits<uint32>::max(), srcItemId))
        {
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_NUMBER");
        }

        RunInventoryItemUnequipCommand(
            player, replyType, fields[1], fields[2], static_cast<uint8>(srcSlot), srcItemId);
        return true;
    }

    if (requestType == "ITEM_DESTROY")
    {
        std::string const token = GetSafeErrorToken(fields, 2);
        if (fields.size() != 7)
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

        if (!IsValidCanonicalRawField(fields[1], kMaxBotNameLength, false))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT_NAME");

        if (!IsValidRequestToken(fields[2]))
            return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");

        uint32 srcBag = 0;
        uint32 srcSlot = 0;
        uint32 srcItemId = 0;
        uint32 srcCount = 0;
        if (!TryParseUint32Field(fields[3], 0, 255, srcBag) ||
            !TryParseUint32Field(fields[4], 0, 255, srcSlot) ||
            !TryParseUint32Field(fields[5], 1, std::numeric_limits<uint32>::max(), srcItemId) ||
            !TryParseUint32Field(fields[6], 1, kMaxInventoryItemDestroyCount, srcCount))
        {
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_NUMBER");
        }

        RunInventoryItemDestroyCommand(
            player, replyType, fields[1], fields[2],
            static_cast<uint8>(srcBag), static_cast<uint8>(srcSlot), srcItemId, srcCount);
        return true;
    }
    if (requestType == "ITEM_USE")
    {
        std::string const token = GetSafeErrorToken(fields, 2);
        if (fields.size() != 7)
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

        if (!IsValidCanonicalRawField(fields[1], kMaxBotNameLength, false))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT_NAME");

        if (!IsValidRequestToken(fields[2]))
            return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");

        uint32 srcBag = 0;
        uint32 srcSlot = 0;
        uint32 srcItemId = 0;
        uint32 srcCount = 0;
        if (!TryParseUint32Field(fields[3], 0, 255, srcBag) ||
            !TryParseUint32Field(fields[4], 0, 255, srcSlot) ||
            !TryParseUint32Field(fields[5], 1, std::numeric_limits<uint32>::max(), srcItemId) ||
            !TryParseUint32Field(fields[6], 1, kMaxInventoryItemUseCount, srcCount))
        {
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_NUMBER");
        }

        RunInventoryItemUseCommand(
            player, replyType, fields[1], fields[2],
            static_cast<uint8>(srcBag), static_cast<uint8>(srcSlot), srcItemId, srcCount);
        return true;
    }

    if (requestType == "BUYBACK_ITEM")
    {
        std::string const token = GetSafeErrorToken(fields, 2);
        if (fields.size() != 7)
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

        if (!IsValidCanonicalRawField(fields[1], kMaxBotNameLength, false))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT_NAME");

        if (!IsValidRequestToken(fields[2]))
            return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");

        uint32 slot = 0;
        uint32 itemId = 0;
        uint32 count = 0;
        uint32 price = 0;
        if (!TryParseUint32Field(fields[3], BUYBACK_SLOT_START, BUYBACK_SLOT_END - 1, slot) ||
            !TryParseUint32Field(fields[4], 1, std::numeric_limits<uint32>::max(), itemId) ||
            !TryParseUint32Field(fields[5], 1, kMaxVendorBuybackCount, count) ||
            !TryParseUint32Field(fields[6], 0, std::numeric_limits<uint32>::max(), price))
        {
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_NUMBER");
        }

        RunVendorBuybackCommand(player, replyType, fields[1], fields[2], slot, itemId, count, price);
        return true;
    }

    if (requestType == "ITEM_SELL")
    {
        std::string const token = GetSafeErrorToken(fields, 2);
        if (fields.size() != 8)
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

        if (!IsValidCanonicalRawField(fields[1], kMaxBotNameLength, false))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT_NAME");

        if (!IsValidRequestToken(fields[2]))
            return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");

        std::string const& guid = fields[7];
        if (!IsInventoryGuidCounter(guid))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_NUMBER");

        uint32 srcBag = 0;
        uint32 srcSlot = 0;
        uint32 srcItemId = 0;
        uint32 srcCount = 0;
        if (!TryParseUint32Field(fields[3], 0, 255, srcBag) ||
            !TryParseUint32Field(fields[4], 0, 255, srcSlot) ||
            !TryParseUint32Field(fields[5], 1, std::numeric_limits<uint32>::max(), srcItemId) ||
            !TryParseUint32Field(fields[6], 1, kMaxInventoryItemSellCount, srcCount))
        {
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_NUMBER");
        }

        RunInventoryItemSellCommand(
            player, replyType, fields[1], fields[2],
            static_cast<uint8>(srcBag), static_cast<uint8>(srcSlot), srcItemId, srcCount, guid);
        return true;
    }

    if (requestType == "ITEM_MOVE")
    {
        std::string const token = GetSafeErrorToken(fields, 2);
        if (fields.size() != 11)
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

        if (!IsValidCanonicalRawField(fields[1], kMaxBotNameLength, false))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT_NAME");

        if (!IsValidRequestToken(fields[2]))
            return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");

        uint32 srcBag = 0;
        uint32 srcSlot = 0;
        uint32 srcItemId = 0;
        uint32 srcCount = 0;
        uint32 dstBag = 0;
        uint32 dstSlot = 0;
        uint32 dstItemId = 0;
        uint32 dstCount = 0;
        if (!TryParseUint32Field(fields[3], 0, 255, srcBag) ||
            !TryParseUint32Field(fields[4], 0, 255, srcSlot) ||
            !TryParseUint32Field(fields[5], 1, std::numeric_limits<uint32>::max(), srcItemId) ||
            !TryParseUint32Field(fields[6], 1, kMaxInventoryItemMoveCount, srcCount) ||
            !TryParseUint32Field(fields[7], 0, 255, dstBag) ||
            !TryParseUint32Field(fields[8], 0, 255, dstSlot) ||
            !TryParseUint32Field(fields[9], 0, std::numeric_limits<uint32>::max(), dstItemId) ||
            !TryParseUint32Field(fields[10], 0, kMaxInventoryItemMoveCount, dstCount))
        {
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_NUMBER");
        }

        if ((dstItemId == 0) != (dstCount == 0))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_DESTINATION_STATE");

        RunInventoryItemMoveCommand(
            player, replyType, fields[1], fields[2],
            static_cast<uint8>(srcBag), static_cast<uint8>(srcSlot), srcItemId, srcCount,
            static_cast<uint8>(dstBag), static_cast<uint8>(dstSlot), dstItemId, dstCount);
        return true;
    }

    if (requestType == "LOOT_RULE_ITEM")
    {
        std::string const token = GetSafeErrorToken(fields, 3);
        if (fields.size() != 6)
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

        std::string const scope = ToUpper(Trim(fields[1]));
        if (fields[1] != scope ||
            (scope != "ALL" && scope != "RAID" && scope != "GROUP" && scope != "PARTY" && scope != "BOT"))
        {
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_SCOPE");
        }

        if (fields[2].size() > kMaxBotNameLength ||
            !IsValidEncodedField(fields[2], kMaxBotNameLength, true))
        {
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_ENCODING");
        }

        std::string target;
        if (!TryUrlDecodeField(fields[2], target, kMaxBotNameLength, true))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_ENCODING");
        if (target != Trim(target))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_TARGET");
        if ((scope == "BOT" && target.empty()) ||
            ((scope == "ALL" || scope == "RAID") && !target.empty()))
        {
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_TARGET");
        }
        if ((scope == "GROUP" || scope == "PARTY") && !target.empty())
        {
            uint32 groupNumber = 0;
            if (!TryParseUint32Field(target, 1, 8, groupNumber))
                return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_TARGET");
        }

        if (!IsValidRequestToken(fields[3]))
            return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");

        std::string const action = ToUpper(Trim(fields[4]));
        if (fields[4] != action || (action != "ADD" && action != "REMOVE"))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_ACTION");

        uint32 itemId = 0;
        if (!TryParseUint32Field(fields[5], 1, std::numeric_limits<uint32>::max(), itemId))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_NUMBER");

        RunLootRuleItemCommand(player, replyType, fields[1], fields[2], fields[3], fields[4], itemId);
        return true;
    }
    if (requestType == "ITEM_DEPOSIT_EXACT")
    {
        std::string const token = GetSafeErrorToken(fields, 2);
        if (fields.size() != 8)
            return SendProtocolError(
                player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

        if (!IsValidCanonicalRawField(fields[1], kMaxBotNameLength, false))
            return SendProtocolError(
                player, replyType, normalized, requestType, token, "BAD_BOT_NAME");

        if (!IsValidRequestToken(fields[2]))
            return SendProtocolError(
                player, replyType, normalized, requestType, "", "BAD_TOKEN");

        std::string const action = ToUpper(Trim(fields[3]));
        if (fields[3] != action ||
            (action != "BANK_DEPOSIT" && action != "GBANK_DEPOSIT"))
        {
            return SendProtocolError(
                player, replyType, normalized, requestType, token, "BAD_ACTION");
        }

        uint32 srcBag = 0;
        uint32 srcSlot = 0;
        uint32 srcItemId = 0;
        uint32 srcCount = 0;
        if (!TryParseUint32Field(fields[4], 0, 255, srcBag) ||
            !TryParseUint32Field(fields[5], 0, 255, srcSlot) ||
            !TryParseUint32Field(
                fields[6], 1, std::numeric_limits<uint32>::max(), srcItemId) ||
            !TryParseUint32Field(
                fields[7], 1, kMaxInventoryItemDepositExactCount, srcCount))
        {
            return SendProtocolError(
                player, replyType, normalized, requestType, token, "BAD_NUMBER");
        }

        RunInventoryItemDepositExactCommand(
            player, replyType, fields[1], fields[2], action,
            static_cast<uint8>(srcBag), static_cast<uint8>(srcSlot),
            srcItemId, srcCount);
        return true;
    }

    if (requestType == "ITEM_TRADE")
    {
        std::string const token = GetSafeErrorToken(fields, 2);
        if (fields.size() != 8)
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

        if (!IsValidCanonicalRawField(fields[1], kMaxBotNameLength, false))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT_NAME");

        if (!IsValidRequestToken(fields[2]))
            return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");

        std::string const& guid = fields[7];
        if (!IsInventoryGuidCounter(guid))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_NUMBER");

        uint32 srcBag = 0;
        uint32 srcSlot = 0;
        uint32 srcItemId = 0;
        uint32 srcCount = 0;
        if (!TryParseUint32Field(fields[3], 0, 255, srcBag) ||
            !TryParseUint32Field(fields[4], 0, 255, srcSlot) ||
            !TryParseUint32Field(fields[5], 1, std::numeric_limits<uint32>::max(), srcItemId) ||
            !TryParseUint32Field(fields[6], 1, kMaxInventoryItemTradeCount, srcCount))
        {
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_NUMBER");
        }

        RunInventoryItemTradeCommand(
            player, replyType, fields[1], fields[2],
            static_cast<uint8>(srcBag), static_cast<uint8>(srcSlot), srcItemId, srcCount, guid);
        return true;
    }

    if (requestType == "ITEM_ACTION")
    {
        std::string const token = GetSafeErrorToken(fields, 2);
        if (fields.size() != 6 && fields.size() != 7)
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

        if (!IsValidCanonicalRawField(fields[1], kMaxBotNameLength, false))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT_NAME");

        if (!IsValidRequestToken(fields[2]))
            return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");

        if (!IsValidProtocolName(fields[3], kMaxRequestTypeLength))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_ACTION");

        uint32 itemId = 0;
        uint32 count = 0;
        std::string const itemAction = ToUpper(fields[3]);
        // V2 callers can distinguish partial sales from a complete failure.
        // Reject unversioned sales before the first inventory mutation.
        bool const bulkSale = itemAction == "SELL_GREY" || itemAction == "SELL_VENDOR";
        if (fields.size() != (bulkSale ? 7u : 6u))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");
        if (bulkSale && fields[6] != "V2")
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_ACTION");

        if (bulkSale || itemAction == "OPEN_ITEMS")
        {
            if (fields[4] != "0" || fields[5] != "0")
                return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_NUMBER");
        }
        else if (!TryParseUint32Field(fields[4], 1, std::numeric_limits<uint32>::max(), itemId) ||
                 !TryParseUint32Field(fields[5], 0, kMaxItemActionCount, count))
        {
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_NUMBER");
        }

        RunInventoryItemActionCommand(player, replyType, fields[1], fields[2], fields[3], fields[4], fields[5]);
        return true;
    }

    // MB_FOLLOW_STAY_ORDER_V1_DISPATCH_BEGIN
    if (requestType == "FOLLOW_ORDER" || requestType == "STAY_ORDER")
    {
        std::string const token = GetSafeErrorToken(fields, 1);
        if (fields.size() != 2)
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

        if (!IsValidRequestToken(fields[1]))
            return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");

        if (requestType == "FOLLOW_ORDER")
            RunFollowOrderCommand(player, replyType, fields[1]);
        else
            RunStayOrderCommand(player, replyType, fields[1]);

        return true;
    }
    // MB_FOLLOW_STAY_ORDER_V1_DISPATCH_END
    // MB_GRIND_ORDER_V1_DISPATCH_BEGIN
    if (requestType == "GRIND_ORDER")
    {
        std::string const token = GetSafeErrorToken(fields, 1);
        if (fields.size() != 2)
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

        if (!IsValidRequestToken(fields[1]))
            return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");

        RunGrindOrderCommand(player, replyType, fields[1]);
        return true;
    }
    // MB_GRIND_ORDER_V1_DISPATCH_END

    // MB_GROUP_ACTION_V1_DISPATCH_BEGIN
    if (requestType == "GROUP_ACTION")
    {
        std::string const token = GetSafeErrorToken(fields, 1);
        if (fields.size() != 3)
            return SendProtocolError(
                player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

        if (!IsValidRequestToken(fields[1]))
            return SendProtocolError(
                player, replyType, normalized, requestType, "", "BAD_TOKEN");

        std::string const action = ToUpper(Trim(fields[2]));
        if (fields[2] != action || !IsAllowedGroupAction(action))
        {
            SendGroupActionAck(
                player, replyType, fields[1], action, 0, 0, 0, "BAD_ACTION");
            return true;
        }

        RunGroupActionCommand(player, replyType, fields[1], action);
        return true;
    }
    // MB_GROUP_ACTION_V1_DISPATCH_END
    // MB_QUEST_ACCEPT_ALL_V1_DISPATCH_BEGIN
    if (requestType == "QUEST_ACCEPT_ALL")
    {
        std::string const token = GetSafeErrorToken(fields, 1);
        if (fields.size() != 2)
            return SendProtocolError(
                player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

        RunQuestAcceptAllCommand(player, replyType, fields[1]);
        return true;
    }
    // MB_QUEST_ACCEPT_ALL_V1_DISPATCH_END
    // MB_QUEST_TALK_V1_DISPATCH_BEGIN

    if (requestType == "QUEST_TALK")

    {

        std::string const token = GetSafeErrorToken(fields, 1);

        if (fields.size() != 2)

            return SendProtocolError(

                player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");



        RunQuestTalkCommand(player, replyType, fields[1]);

        return true;

    }

    // MB_QUEST_TALK_V1_DISPATCH_END
    // MB_QUEST_GAMEOBJECT_USE_V1_DISPATCH_BEGIN
    if (requestType == "QUEST_GAMEOBJECT_USE")
    {
        std::string const token = GetSafeErrorToken(fields, 1);
        if (fields.size() != 4)
            return SendProtocolError(
                player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

        if (!IsValidRequestToken(fields[1]))
            return SendProtocolError(
                player, replyType, normalized, requestType, "", "BAD_TOKEN");

        std::string botName;
        if (!TryUrlDecodeField(fields[2], botName, kMaxBotNameLength, false) ||
            botName != Trim(botName))
        {
            return SendProtocolError(
                player, replyType, normalized, requestType, token, "BAD_BOT_NAME");
        }

        std::string gameObjectName;
        if (!TryUrlDecodeField(fields[3], gameObjectName, kMaxCommandLength, false) ||
            gameObjectName != Trim(gameObjectName))
        {
            return SendProtocolError(
                player, replyType, normalized, requestType, token, "BAD_GAMEOBJECT_NAME");
        }

        RunQuestGameObjectUseCommand(
            player,
            replyType,
            fields[1],
            botName,
            gameObjectName);
        return true;
    }
    // MB_QUEST_GAMEOBJECT_USE_V1_DISPATCH_END
    // MB_QUEST_REWARD_V1_DISPATCH_BEGIN
    if (requestType == "QUEST_REWARD")
    {
        std::string const token = GetSafeErrorToken(fields, 1);
        if (fields.size() != 4)
            return SendProtocolError(
                player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

        if (!IsValidRequestToken(fields[1]))
            return SendProtocolError(
                player, replyType, normalized, requestType, "", "BAD_TOKEN");

        std::string botName;
        if (!TryUrlDecodeField(fields[2], botName, kMaxBotNameLength, false) ||
            botName != Trim(botName))
        {
            return SendProtocolError(
                player, replyType, normalized, requestType, token, "BAD_BOT_NAME");
        }

        std::string itemLink;
        if (!TryUrlDecodeField(fields[3], itemLink, kMaxCommandLength, false) ||
            itemLink != Trim(itemLink))
        {
            return SendProtocolError(
                player, replyType, normalized, requestType, token, "BAD_ITEM_LINK");
        }

        RunQuestRewardCommand(
            player,
            replyType,
            fields[1],
            botName,
            itemLink);
        return true;
    }
    // MB_QUEST_REWARD_V1_DISPATCH_END
    // MB_RTSC_ORDER_V1_DISPATCH_BEGIN
    if (requestType == "RTSC_ORDER")
    {
        std::string const token = GetSafeErrorToken(fields, 1);
        if (fields.size() != 6)
            return SendProtocolError(
                player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

        RunRtscOrderCommand(
            player,
            replyType,
            fields[1],
            fields[2],
            fields[3],
            fields[4],
            fields[5]);
        return true;
    }
    // MB_RTSC_ORDER_V1_DISPATCH_END
// MB_ATTACK_ORDER_V1_DISPATCH_BEGIN
if (requestType == "ATTACK_ORDER")
{
    std::string const token = GetSafeErrorToken(fields, 1);
    if (fields.size() != 3)
        return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

    if (!IsValidRequestToken(fields[1]))
        return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");

    RunAttackOrderCommand(player, replyType, fields[1], fields[2]);
    return true;
}
// MB_ATTACK_ORDER_V1_DISPATCH_END
// MB_SPELLBOOK_CAST_V1_DISPATCH_BEGIN
if (requestType == "SPELLBOOK_CAST")
{
    std::string const token = GetSafeErrorToken(fields, 2);
    if (fields.size() != 4)
        return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

    if (!IsValidEncodedField(fields[1], kMaxBotNameLength, false))
        return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT_NAME");

    std::string botName;
    if (!TryUrlDecodeField(fields[1], botName, kMaxBotNameLength, false) ||
        botName != Trim(botName) || botName.empty())
    {
        return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT_NAME");
    }

    if (!IsValidRequestToken(fields[2]))
        return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");

    uint32 spellId = 0;
    if (!TryParseUint32Field(fields[3], 1, std::numeric_limits<uint32>::max(), spellId))
        return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_NUMBER");

    RunSpellbookCastCommand(player, replyType, botName, fields[2], spellId);
    return true;
}
// MB_SPELLBOOK_CAST_V1_DISPATCH_END
// MB_SPELLBOOK_IGNORE_V1_DISPATCH_BEGIN
if (requestType == "SPELLBOOK_IGNORE")
{
    std::string const token = GetSafeErrorToken(fields, 2);
    if (fields.size() != 5)
        return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

    if (!IsValidEncodedField(fields[1], kMaxBotNameLength, false))
        return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT_NAME");

    std::string botName;
    if (!TryUrlDecodeField(fields[1], botName, kMaxBotNameLength, false) ||
        botName != Trim(botName) || botName.empty())
    {
        return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT_NAME");
    }

    if (!IsValidRequestToken(fields[2]))
        return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");

    uint32 spellId = 0;
    if (!TryParseUint32Field(fields[3], 1, std::numeric_limits<uint32>::max(), spellId))
        return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_NUMBER");

    if (fields[4] != "IGNORE" && fields[4] != "ALLOW")
        return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_ACTION");

    RunSpellbookIgnoreCommand(player, replyType, botName, fields[2], spellId, fields[4]);
    return true;
}
// MB_SPELLBOOK_IGNORE_V1_DISPATCH_END
// MB_HUNTER_PET_CONTROL_V1_DISPATCH_BEGIN
if (requestType == "HUNTER_PET_CONTROL")
{
    std::string const token = GetSafeErrorToken(fields, 2);
    if (fields.size() != 4)
        return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

    if (!IsValidEncodedField(fields[1], kMaxBotNameLength, false))
        return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT_NAME");

    std::string botName;
    if (!TryUrlDecodeField(fields[1], botName, kMaxBotNameLength, false) ||
        botName != Trim(botName) || botName.empty())
    {
        return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT_NAME");
    }

    if (!IsValidRequestToken(fields[2]))
        return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");

    std::string const action = ToUpper(Trim(fields[3]));
    if (fields[3] != action || !IsAllowedHunterPetControlAction(action))
    {
        SendHunterPetControlAck(player, replyType, fields[2], botName, action, "NONE", "BAD_ACTION");
        return true;
    }

    RunHunterPetControlCommand(player, replyType, botName, fields[2], action);
    return true;
}
// MB_HUNTER_PET_CONTROL_V1_DISPATCH_END
// MB_HUNTER_PET_MANAGE_V1_DISPATCH_BEGIN
if (requestType == "HUNTER_PET_MANAGE")
{
    std::string const token = GetSafeErrorToken(fields, 2);
    if (fields.size() != 5)
        return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

    if (!IsValidEncodedField(fields[1], kMaxBotNameLength, false))
        return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT_NAME");

    std::string botName;
    if (!TryUrlDecodeField(fields[1], botName, kMaxBotNameLength, false) ||
        botName != Trim(botName) || botName.empty())
    {
        return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT_NAME");
    }

    if (!IsValidRequestToken(fields[2]))
        return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");

    std::string const action = ToUpper(Trim(fields[3]));
    if (fields[3] != action || !IsAllowedHunterPetManageAction(action))
    {
        SendHunterPetManageAck(player, replyType, fields[2], botName, action, 0, "", "BAD_ACTION");
        return true;
    }

    if (!IsValidEncodedField(fields[4], 96, true))
    {
        SendHunterPetManageAck(player, replyType, fields[2], botName, action, 0, "", "BAD_ARGUMENT");
        return true;
    }

    std::string argument;
    if (!TryUrlDecodeField(fields[4], argument, 96, true))
    {
        SendHunterPetManageAck(player, replyType, fields[2], botName, action, 0, "", "BAD_ARGUMENT");
        return true;
    }

    RunHunterPetManageCommand(player, replyType, botName, fields[2], action, argument);
    return true;
}
// MB_HUNTER_PET_MANAGE_V1_DISPATCH_END

    // MB_BOT_MAINTENANCE_V1_DISPATCH_BEGIN
    if (requestType == "BOT_MAINTENANCE")
    {
        std::string const token = GetSafeErrorToken(fields, 2);
        if (fields.size() != 3)
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

        if (!IsValidEncodedField(fields[1], kMaxBotNameLength, false))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT_NAME");

        std::string botName;
        if (!TryUrlDecodeField(fields[1], botName, kMaxBotNameLength, false) ||
            botName != Trim(botName) || botName.empty())
        {
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT_NAME");
        }

        if (!IsValidRequestToken(fields[2]))
            return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");

        RunBotMaintenanceCommand(player, replyType, botName, fields[2]);
        return true;
    }
    // MB_BOT_MAINTENANCE_V1_DISPATCH_END

    // MB_BOT_WIPE_V1_DISPATCH_BEGIN
    if (requestType == "BOT_WIPE")
    {
        std::string const token = GetSafeErrorToken(fields, 2);
        if (fields.size() != 3)
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

        if (!IsValidEncodedField(fields[1], kMaxBotNameLength, false))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT_NAME");

        std::string botName;
        if (!TryUrlDecodeField(fields[1], botName, kMaxBotNameLength, false) ||
            botName != Trim(botName) || botName.empty())
        {
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT_NAME");
        }

        if (!IsValidRequestToken(fields[2]))
            return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");

        RunBotWipeCommand(player, replyType, botName, fields[2]);
        return true;
    }
    // MB_BOT_WIPE_V1_DISPATCH_END

    // MB_BOT_SUMMON_V1_DISPATCH_BEGIN
    if (requestType == "BOT_SUMMON")
    {
        std::string const token = GetSafeErrorToken(fields, 2);
        if (fields.size() != 3)
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

        if (!IsValidEncodedField(fields[1], kMaxBotNameLength, false))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT_NAME");

        std::string botName;
        if (!TryUrlDecodeField(fields[1], botName, kMaxBotNameLength, false) ||
            botName != Trim(botName) || botName.empty())
        {
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT_NAME");
        }

        if (!IsValidRequestToken(fields[2]))
            return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");

        RunBotSummonCommand(player, replyType, botName, fields[2]);
        return true;
    }
    // MB_BOT_SUMMON_V1_DISPATCH_END
    // MB_BOT_RELEASE_V1_DISPATCH_BEGIN
    if (requestType == "BOT_RELEASE")
    {
        std::string const token = GetSafeErrorToken(fields, 2);
        if (fields.size() != 3) return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");
        if (!IsValidEncodedField(fields[1], kMaxBotNameLength, false)) return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT_NAME");
        std::string botName;
        if (!TryUrlDecodeField(fields[1], botName, kMaxBotNameLength, false) || botName != Trim(botName) || botName.empty()) return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_BOT_NAME");
        if (!IsValidRequestToken(fields[2])) return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");
        RunBotReleaseCommand(player, replyType, botName, fields[2]);
        return true;
    }
    // MB_BOT_RELEASE_V1_DISPATCH_END

    if (requestType == "STRATEGY")
    {
        std::string const token = GetSafeErrorToken(fields, 3);
        if (fields.size() != 6)
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

        std::string const scope = ToUpper(fields[1]);
        if ((scope != "ALL" && scope != "RAID" && scope != "GROUP" && scope != "PARTY" && scope != "BOT") ||
            fields[1] != scope)
        {
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_SCOPE");
        }

        if (!IsValidEncodedField(fields[2], kMaxBotNameLength, true))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_ENCODING");

        std::string decodedTarget;
        if (!TryUrlDecodeField(fields[2], decodedTarget, kMaxBotNameLength, true) ||
            (scope == "BOT" && Trim(decodedTarget).empty()) ||
            (scope != "BOT" && !Trim(decodedTarget).empty()))
        {
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_TARGET");
        }

        if (!IsValidRequestToken(fields[3]))
            return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");

        if (fields[4] != "C" && fields[4] != "N")
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_STATE");

        if (!IsValidEncodedField(fields[5], kMaxCommandLength, false))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_ENCODING");

        RunStrategyMutationCommand(player, replyType, fields[1], fields[2], fields[3], fields[4], fields[5]);
        return true;
    }

    if (requestType == "FORMATION" || requestType == "COMBAT" || requestType == "POSITION" ||
        requestType == "LOOT" || requestType == "RTI")
    {
        std::string const token = GetSafeErrorToken(fields, 3);
        if (fields.size() != 5)
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_FIELD_COUNT");

        if (!IsValidCanonicalRawField(fields[1], 8, false))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_SCOPE");

        if (!IsValidEncodedField(fields[2], kMaxBotNameLength, true))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_ENCODING");

        if (!IsValidRequestToken(fields[3]))
            return SendProtocolError(player, replyType, normalized, requestType, "", "BAD_TOKEN");

        std::size_t const commandLimit = requestType == "FORMATION" ? 16 : kMaxCommandLength;
        if (!IsValidEncodedField(fields[4], commandLimit, false))
            return SendProtocolError(player, replyType, normalized, requestType, token, "BAD_ENCODING");

        if (requestType == "FORMATION")
            RunFormationCommand(player, replyType, fields[1], fields[2], fields[3], fields[4]);
        else if (requestType == "COMBAT")
            RunCombatCommand(player, replyType, fields[1], fields[2], fields[3], fields[4]);
        else if (requestType == "POSITION")
            RunPositionCommand(player, replyType, fields[1], fields[2], fields[3], fields[4]);
        else if (requestType == "LOOT")
            RunLootCommand(player, replyType, fields[1], fields[2], fields[3], fields[4]);
        else
            RunRTICommand(player, replyType, fields[1], fields[2], fields[3], fields[4]);

        return true;
    }

    return SendProtocolError(player, replyType, normalized, requestType, "", "UNKNOWN_RUN");
}

class MultiBotBridgePlayerScript final : public PlayerScript
{
public:
    MultiBotBridgePlayerScript() : PlayerScript("MultiBotBridgePlayerScript") {}
    using PlayerScript::OnPlayerCanUseChat;

    bool TryHandle(Player* player, uint32 type, uint32 lang, std::string& msg)
    {
        if (!player)
            return false;

        std::string payload;
        std::string reason;
        BridgePayloadStatus const status = TryExtractBridgePayload(lang, msg, payload, reason);
        if (status == BridgePayloadStatus::NotBridge)
            return false;

        ChatMsg const replyType = NormalizeReplyChatType(type);
        if (status == BridgePayloadStatus::Invalid)
        {
            if (BridgeConsoleLogsEnabled())
            {
                LOG_WARN(
                    "playerbots",
                    "MultiBotBridge rejected player={} reason={} wireBytes={} type={}",
                    player->GetName(),
                    SanitizeLogValue(reason, 32),
                    msg.size(),
                    type);
            }

            LogBridgeRejectionToFile(player, reason, msg.size(), type);
            SendProtocolError(player, replyType, "", "", "", reason);
            return true;
        }

        std::pair<std::string, std::string> const packet = SplitOnce(payload, kFieldSeparator);

        if (BridgeConsoleLogsEnabled())
        {
            LOG_INFO(
                "playerbots",
                "MultiBotBridge RX player={} opcode={} payloadBytes={} wireBytes={} type={}",
                player->GetName(),
                SanitizeLogValue(packet.first, kMaxOpcodeLength),
                packet.second.size(),
                msg.size(),
                type);
        }

        LogBridgePacketToFile("RX", player, packet.first, packet.second.size(), msg.size(), type);
        return HandleBridgeOpcode(player, replyType, packet.first, packet.second);
    }

    void OnPlayerJustDied(Player* player) override
    {
        NotifyBotDeath(player);
    }

    void OnPlayerCreateItem(Player* player, Item* item, uint32 /*count*/) override
    {
        NotifyPendingWarlockStoneItemCreated(player, item);
        NotifyPendingOrdinaryWarlockStoneItemCreated(player, item);
    }

    void OnPlayerAfterSetVisibleItemSlot(Player* player, uint8 slot, Item* item) override
    {
        NotifyEquipEvent(player, slot, item);
    }

    void OnPlayerAfterUpdate(Player* player, uint32 /*p_time*/) override
    {
        FlushEquipEvents(player);
        CheckGatheringAlerts(player);
    }

    void OnPlayerBeforeLogout(Player* player) override
    {
        ClearLootAdviceBudget(player);
        ClearEquipEventState(player);
        if (player)
            player->CustomData.Erase(gatheringKey);
        CancelPendingWarlockStoneSwitch(player, "STONE_LOGOUT", false);
        CancelPendingOrdinaryWarlockStoneSwitchesForPlayer(player, "STONE_LOGOUT", false);
        if (player && gHasQuestProgressWatches)
            gQuestProgressRemovals.add({ObjectGuid::Empty, player->GetGUID()});
    }

    void OnPlayerMapChanged(Player* player) override
    {
        if (player)
            if (auto* state = player->CustomData.Get<GatheringAlertState>(gatheringKey))
                state->Reported.clear();
        ClearEquipEventState(player);
        CancelPendingWarlockStoneSwitch(player, "STONE_MAP_CHANGED", true);
        CancelPendingOrdinaryWarlockStoneSwitchesForPlayer(player, "STONE_MAP_CHANGED", true);
    }

    bool OnPlayerCanUseChat(Player* player, uint32 type, uint32 lang, std::string& msg, Player* /*receiver*/) override
    {
        return !TryHandle(player, type, lang, msg);
    }

    bool OnPlayerCanUseChat(Player* player, uint32 type, uint32 lang, std::string& msg, Group* /*group*/) override
    {
        return !TryHandle(player, type, lang, msg);
    }

    bool OnPlayerCanUseChat(Player* player, uint32 type, uint32 lang, std::string& msg, Guild* /*guild*/) override
    {
        return !TryHandle(player, type, lang, msg);
    }

    bool OnPlayerCanUseChat(Player* player, uint32 type, uint32 lang, std::string& msg, Channel* /*channel*/) override
    {
        return !TryHandle(player, type, lang, msg);
    }
};
} // namespace

void AddSC_multibot_bridge()
{
    if (BridgeConsoleLogsEnabled())
        LOG_INFO("server.loading", "mod-multibot-bridge loaded");
    WriteBridgeFileLog("STARTUP mod-multibot-bridge loaded");
    new MultiBotBridgePlayerScript();
    new GatheringAlertConfig();
    new QuestProgressGroupScript();
    new QuestProgressWorldScript();
}
