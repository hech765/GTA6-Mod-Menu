#include "player.hpp"
#include "native_call.hpp"
#include "script_dispatch.hpp"
#include "seh_guard.hpp"
#include "vehicles.hpp"
#include "wallet.hpp"
#include "weapons.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <random>
#include <sstream>

namespace mm::player {
namespace {

// Verified GTA VI Xbox 1.0.2.1 RVAs (PE timestamp 0x6AF783D4)
constexpr uintptr_t kInfoRva                = 0x0AB56E38u; // local player CPed*
constexpr uintptr_t kRadioMgrRva            = 0x0AB5CDF8u; // radio manager -> +0xF90 = current vehicle*
constexpr uintptr_t kRadioVtableRva         = 0x061DA110u;
constexpr size_t    kRadioPlayerVehOff      = 0xF90;
constexpr uintptr_t kMissionFlagRva         = 0x098F84A8u; // uint8_t written by SET_MISSION_FLAG (0x03E95DD0)

// Story VM arena for ScriptCharacterPhysique (verified 1.0.2.1)
constexpr uintptr_t kVmArenaBaseRva         = 0x0ABCE178u;
constexpr uintptr_t kVmArenaSizeRva         = 0x0ABCE1B0u;
constexpr uintptr_t kVmMapTypeRva           = 0x0ABC4750u;

// Live PlayerSavedOutfits table (verified 1.0.2.1 at 0x141AAA7A5)
constexpr uintptr_t kSavedOutfitsArrRva     = 0x078ABA10u; // CharacterSavedOutfits* (stride 0x948)
constexpr uintptr_t kSavedOutfitsCntRva     = 0x078ABA18u; // uint16_t count

// Live Relationship object pointer (verified 1.0.2.1 at 0x145F18490)
constexpr uintptr_t kRelObjectPtrRva        = 0x0A94B7A8u; // +0x17C pts, +0x188 high, +0x18C low, +0x191 blocked
constexpr size_t    kRelHighOff             = 0x188;
constexpr size_t    kRelLowOff              = 0x18C;
constexpr size_t    kRelBlockedOff          = 0x191;

// Direct C++ engine function RVAs (all verified against game_scarlett_master.exe)
constexpr uintptr_t kGetPlayerCharHashRva   = 0x020F4D80u;
constexpr uintptr_t kGetEntityHealthFltRva  = 0x002BA4E0u;
constexpr uintptr_t kGetEntityMaxHealthRva  = 0x03C2FDF0u;
constexpr uintptr_t kSetPedHealthRva        = 0x04BEFAE0u;
constexpr uintptr_t kGetPedDamageFlagsRva   = 0x051CCAF0u;
constexpr uintptr_t kSetInvincibleFlagRva   = 0x01A33B30u;
constexpr uintptr_t kClearInvincibleFlagRva = 0x01171240u;
constexpr uintptr_t kSetEntityInvincFBRva   = 0x0157B6A0u;
constexpr uintptr_t kSetEntityDamageFlagRva = 0x0157B6C0u;
constexpr uintptr_t kGetPedVitalMaxRva      = 0x04BE9730u;
constexpr uintptr_t kSetPedVitalRva         = 0x04BE2480u;
constexpr uintptr_t kRestorePedStaminaRva   = 0x05B7EF60u;
constexpr uintptr_t kClearPedBloodRva       = 0x05E8F500u;
constexpr uintptr_t kClearPedWetnessRva     = 0x058BE3B0u;
constexpr uintptr_t kIsSpecAbilEnabledRva   = 0x04515620u;
constexpr uintptr_t kGetSpecAbilAmountRva   = 0x04516C50u;
constexpr uintptr_t kChargeSpecAbilRva      = 0x05AB51B0u;
constexpr uintptr_t kGetCharIdRva           = 0x04516D70u;
constexpr uintptr_t kGetCharAttrRankRva     = 0x04C08FC0u;
constexpr uintptr_t kSetCharAttrRankRva     = 0x04C03DC0u;
constexpr uintptr_t kGetPedAttrRankRva      = 0x0594F070u;
constexpr uintptr_t kSetPedAttrBaseRankRva  = 0x04C03EE0u;
constexpr uintptr_t kStatIdIsValidRva       = 0x0447C820u;
constexpr uintptr_t kStatIdGetIntRva        = 0x0447C900u;
constexpr uintptr_t kStatIdSetIntRva        = 0x0447C600u;
constexpr uintptr_t kEntityCoordsRva        = 0x003501B0u;
constexpr uintptr_t kGetModelInfoByIdxRva   = 0x04E929D0u;
constexpr uintptr_t kIsSwitchInProgRva      = 0x020F3230u;
constexpr uintptr_t kTeleportSwitchRva      = 0x0447E010u;
constexpr uintptr_t kGetSwitchStateRva      = 0x044849F0u;
constexpr uintptr_t kStopSwitchRva          = 0x0447BDA0u;
constexpr uintptr_t kGetActiveOutfitSlotRva = 0x01AAA7A0u;
constexpr uintptr_t kResolveLookInvRva      = 0x01143140u;
constexpr uintptr_t kEquipSavedOutfitRva    = 0x027718B0u;
constexpr uintptr_t kSetActiveOutfitSlotRva = 0x02771980u;
constexpr uintptr_t kSetOutfitDirtyFlagRva  = 0x02771BD0u;

// Safety guard RVAs (verified 1.0.2.1)
constexpr uintptr_t kIsScreenFadedOutRva    = 0x0208DB70u; // uint8 ()
constexpr uintptr_t kIsScreenFadingOutRva   = 0x0208DB60u; // uint8 ()
constexpr uintptr_t kIsPedDeadOrDyingEcsRva = 0x04E23920u; // uint8 (uint32 ecs_handle)
constexpr uintptr_t kIsCollisionOutsideRva  = 0x03E93B20u; // uint8 (const Vec4* pos)
constexpr uintptr_t kIsGameplayCamRenderRva = 0x0208DBE0u; // uint8 ()
constexpr uintptr_t kSetMissionFlagInnerRva = 0x03E95DD0u; // verifies kMissionFlagRva = 0x098F84A8

// Weapon / Infinite Ammo RVAs (verified 1.0.2.1)
constexpr uintptr_t kPlayerPedIdInnerRva         = 0x05172940u; // void (ScriptEntity* out)
constexpr uintptr_t kGetCurrentPedWeaponInnerRva = 0x0213CCD0u; // uint8 (const ScriptEntity*, uint32*, int, uint8)
constexpr uintptr_t kSetPedInfiniteAmmoInnerRva  = 0x04AA08E0u; // void (const ScriptEntity*, uint8 on, uint32 weapon)
constexpr uintptr_t kGetPedInfiniteAmmoInnerRva  = 0x014F1FB0u; // uint8 (const ScriptEntity*, uint32 weapon)
constexpr uintptr_t kGetPedAmmoTypeInnerRva      = 0x05A8C8D0u; // uint32 (const ScriptEntity*, uint32 weapon)
constexpr uintptr_t kGetMaxAmmoInnerRva          = 0x0149E3F0u; // uint8 (uintptr_t ped, int* out_max, uint32 weapon)
constexpr uintptr_t kSetPedAmmoByTypeInnerRva    = 0x05BEBE90u; // void (const ScriptEntity*, uint32 ammo_type, int amt, uint32 reason)

// Criminal Profile (Temperament) RVAs (verified 1.0.2.1)
constexpr uintptr_t kCrimGetScoreInnerRva        = 0x04516290u; // float (uint32 char_key)
constexpr uintptr_t kCrimSetScoreInnerRva        = 0x0450FB70u; // void (uint32 char_key, float score)
constexpr uintptr_t kCrimGetProfileInnerRva      = 0x045162C0u; // int (uint32 char_key) -> 7,5,4,2
constexpr uintptr_t kCrimGetConditionInnerRva    = 0x045162F0u; // int (uint32 char_key) -> 3 = Irredeemable
constexpr uintptr_t kCrimSetConditionInnerRva    = 0x0450FBE0u; // void (uint32 char_key, int cond)

// Relationship (Jason & Lucia) RVAs (verified 1.0.2.1)
constexpr uintptr_t kRelGetInnerRva              = 0x05F18490u; // float ()
constexpr uintptr_t kRelSetInnerRva              = 0x0450FDC0u; // void (int points, int zero)
constexpr uintptr_t kRelSetGradeInnerRva         = 0x0450FDD0u; // void (int grade)

// Verified GTA VI 1.0.2.1 Native Wrapper RVAs (NativeCtx ABI via native_call.hpp)
constexpr uintptr_t kNatArmourProfileRva         = 0x04BD7960u;
constexpr uintptr_t kNatSetInfAmmoClipRva        = 0x04A90C30u;
constexpr uintptr_t kNatGetWantedLevelRva        = 0x03E885A0u;
constexpr uintptr_t kNatClearWantedLevelRva      = 0x03E83400u;
constexpr uintptr_t kNatSetMaxWantedRva          = 0x03E90B70u;
constexpr uintptr_t kNatGetMaxWantedRva          = 0x03E86760u;
constexpr uintptr_t kNatSetMaxWanted2Rva         = 0x03E90BC0u;
constexpr uintptr_t kNatDisableWantedRva         = 0x03E91860u;
constexpr uintptr_t kNatRaiseWantedRva           = 0x03E91DB0u;
constexpr uintptr_t kNatPoliceIgnoreRva          = 0x03E90FF0u;
constexpr uintptr_t kNatEveryoneIgnoreRva        = 0x03E90490u;
constexpr uintptr_t kNatBlockAmbientRva          = 0x04BD5C60u;
constexpr uintptr_t kNatNoShockingRva            = 0x03C17800u;
constexpr uintptr_t kNatSetCanRagdollRva         = 0x04BD83B0u;
constexpr uintptr_t kNatSetCanRagdollImpactRva   = 0x04BD8330u;
constexpr uintptr_t kNatSetRagdollBlockRva       = 0x04BDB3B0u;
constexpr uintptr_t kNatClearRagdollBlockRva     = 0x04BC8860u;
constexpr uintptr_t kNatSetKnockedOffVehRva      = 0x04BF8DA0u;
constexpr uintptr_t kNatSetMoveRateRva           = 0x04BD6370u;
constexpr uintptr_t kNatGetSpeedVecRva           = 0x03C0A880u;
constexpr uintptr_t kNatGetForwardVecRva         = 0x03C09E60u;
constexpr uintptr_t kNatIsEntityInAirRva         = 0x03C0DED0u;
constexpr uintptr_t kNatIsPedJumpingRva          = 0x04BD0EA0u;
constexpr uintptr_t kNatIsPedOnFootRva           = 0x04BD1280u;
constexpr uintptr_t kNatIsPedRagdollRva          = 0x04BD1410u;
constexpr uintptr_t kNatIsPedSwimmingRva         = 0x04BD1AB0u;
constexpr uintptr_t kNatIsPedClimbingRva         = 0x04BCFF40u;
constexpr uintptr_t kNatIsPedSprintingRva        = 0x044C14B0u;
constexpr uintptr_t kNatIsPedRunningRva          = 0x044C1430u;
constexpr uintptr_t kNatIsPedWalkingRva          = 0x044C09C0u;
constexpr uintptr_t kNatSetEntityVelRva          = 0x03C14F10u;
constexpr uintptr_t kNatApplyForceRva            = 0x03C05850u;
constexpr uintptr_t kNatClearTasksImmRva         = 0x044BD5C0u;
constexpr uintptr_t kNatGetSecondaryPedRva       = 0x04500980u;
constexpr uintptr_t kNatDoesEntityExistRva       = 0x03C07510u;
constexpr uintptr_t kNatIsEntityDeadRva          = 0x03C0DDB0u;
constexpr uintptr_t kNatGetEntityCoordsRva       = 0x03C09D00u;
constexpr uintptr_t kNatGetEntityHeadingRva      = 0x03C09ED0u;
constexpr uintptr_t kNatSetEntityCoordsNoOffRva  = 0x03C136D0u;
constexpr uintptr_t kNatSetEntityHeadingRva      = 0x03C13B80u;
constexpr uintptr_t kNatFreezeEntityRva          = 0x03C08A00u;
constexpr uintptr_t kNatSetEntityVisibleRva      = 0x03C14F80u;
constexpr uintptr_t kNatGetPersCharRva           = 0x04BD3B00u;
constexpr uintptr_t kNatGetPersCharPedRva        = 0x04BCE040u;
constexpr uintptr_t kNatChangePlayerPedRva       = 0x044FCEA0u;

// Wardrobe Anywhere + MetaPed Character Looks RVAs (verified 1.0.2.1)
constexpr uintptr_t kVmOldHeapRva                = 0x0ABCE1E8u;
constexpr uintptr_t kScriptCallRva               = 0x03DE1F10u;
constexpr uintptr_t kLookResolvePedRva           = 0x0526E340u;
constexpr uintptr_t kLookModelInfoRva            = 0x000BF810u;
constexpr uintptr_t kLookDefaultLookRva          = 0x05B56080u;
constexpr uintptr_t kLookRequestAssetRva         = 0x007A0E80u;
constexpr uintptr_t kLookIsResidentRva           = 0x019E4DD0u;
constexpr uintptr_t kLookOutfitRecordRva         = 0x02778940u;
constexpr uintptr_t kLookDirectEquipRva          = 0x019E4E60u;

constexpr int   kSixStarScoreCap = 20000;
constexpr int   kRagdollBlockAll = 0x3FFFF & ~(1 << 12);
constexpr float kGravity         = 9.81f;

constexpr uint32_t kJasonHash     = 0x072B3FF4u;
constexpr uint32_t kLuciaHash     = 0xD058819Fu;
constexpr uint32_t kJasonScope    = 0x25350E5Cu;
constexpr uint32_t kLuciaScope    = 0xB3634B85u;
constexpr uint32_t kJasonCrimKey  = 0x257E5BACu; // joaat("jason")
constexpr uint32_t kLuciaCrimKey  = 0x2FE5AF54u; // joaat("lucia")
constexpr uint32_t kUnarmedWeapon = 0x5595784Fu;
constexpr uint32_t kOutfitLabelUndressed = 0xCBE62F7Cu;
constexpr uint32_t kInvincHash    = 0x48391B87u;

constexpr int kAttrWeight     = 14;
constexpr int kAttrMuscle     = 29;
constexpr int kAttrMaxHealth  = 30;
constexpr int kAttrMaxStamina = 31;
constexpr int kAttrMaxSane    = 1000;
constexpr int kRewardPerLevel = 10;
constexpr int kTopRegular     = 3;

constexpr uint32_t kListedSavedOutfitSlots[10] = {
    0x563E915Au, 0x6D89BEDCu, 0x880274E1u, 0x9C0B9D3Bu, 0x9DC7A0B3u,
    0xB8A05664u, 0xCA6379EAu, 0xE251A9C6u, 0xFD375F91u, 0xFEFD631Du,
};

struct Sig {
    const char* name;
    uint32_t rva;
    uint8_t bytes[12];
};

constexpr Sig kPlayerSigs[] = {
    {"kGetPlayerCharHashRva",   uint32_t(kGetPlayerCharHashRva),   {0x56, 0x48, 0x83, 0xEC, 0x20, 0xE8, 0xA6, 0xB5, 0x3B, 0xFE, 0x31, 0xF6}},
    {"kGetEntityHealthFltRva",  uint32_t(kGetEntityHealthFltRva),  {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x0F, 0xB6, 0x41, 0x30, 0x4C}},
    {"kGetEntityMaxHealthRva",  uint32_t(kGetEntityMaxHealthRva),  {0x56, 0x48, 0x83, 0xEC, 0x30, 0x31, 0xC0, 0x48, 0x85, 0xC9, 0x74, 0x2B}},
    {"kSetPedHealthRva",        uint32_t(kSetPedHealthRva),        {0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x68, 0xC5, 0xF8, 0x29, 0x7C}},
    {"kGetPedDamageFlagsRva",   uint32_t(kGetPedDamageFlagsRva),   {0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x8B, 0x15, 0xAB, 0xEC, 0x77}},
    {"kSetInvincibleFlagRva",   uint32_t(kSetInvincibleFlagRva),   {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53}},
    {"kClearInvincibleFlagRva", uint32_t(kClearInvincibleFlagRva), {0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x28, 0x44, 0x89, 0xC6}},
    {"kSetEntityInvincFBRva",   uint32_t(kSetEntityInvincFBRva),   {0x48, 0x85, 0xC9, 0x74, 0x0D, 0x41, 0x89, 0xD0, 0xBA, 0x04, 0x00, 0x00}},
    {"kSetEntityDamageFlagRva", uint32_t(kSetEntityDamageFlagRva), {0x56, 0x48, 0x83, 0xEC, 0x20, 0x89, 0xD6, 0x45, 0x84, 0xC0, 0x75, 0x16}},
    {"kGetPedVitalMaxRva",      uint32_t(kGetPedVitalMaxRva),      {0x48, 0x83, 0xEC, 0x28, 0x48, 0x85, 0xC9, 0x74, 0x19, 0x8B, 0x89, 0x9C}},
    {"kSetPedVitalRva",         uint32_t(kSetPedVitalRva),         {0x41, 0xB1, 0x01, 0xE9, 0x08, 0x00, 0x00, 0x00, 0xCC, 0xCC, 0xCC, 0xCC}},
    {"kRestorePedStaminaRva",   uint32_t(kRestorePedStaminaRva),   {0x48, 0x83, 0xEC, 0x38, 0xC5, 0xF8, 0x29, 0x74, 0x24, 0x20, 0x48, 0x85}},
    {"kClearPedBloodRva",       uint32_t(kClearPedBloodRva),       {0x48, 0x83, 0xEC, 0x28, 0x48, 0x85, 0xC9, 0x74, 0x10, 0x8B, 0x89, 0x9C}},
    {"kClearPedWetnessRva",     uint32_t(kClearPedWetnessRva),     {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x48, 0x85, 0xC9, 0x74, 0x65, 0x48}},
    {"kIsSpecAbilEnabledRva",   uint32_t(kIsSpecAbilEnabledRva),   {0x56, 0x48, 0x83, 0xEC, 0x20, 0x89, 0xD6, 0xE8, 0x14, 0xA7, 0xB3, 0x00}},
    {"kGetSpecAbilAmountRva",   uint32_t(kGetSpecAbilAmountRva),   {0x56, 0x48, 0x83, 0xEC, 0x20, 0x89, 0xD6, 0xE8, 0x14, 0x17, 0xD3, 0xFC}},
    {"kChargeSpecAbilRva",      uint32_t(kChargeSpecAbilRva),      {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x30, 0xC5, 0xF8, 0x29, 0x74, 0x24}},
    {"kGetCharIdRva",           uint32_t(kGetCharIdRva),           {0x56, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x89, 0xCE, 0x89, 0xD1, 0xE8, 0xD1}},
    {"kGetCharAttrRankRva",     uint32_t(kGetCharAttrRankRva),     {0x56, 0x48, 0x83, 0xEC, 0x20, 0x89, 0xD6, 0xE8, 0x54, 0xDC, 0xF2, 0xFC}},
    {"kSetCharAttrRankRva",     uint32_t(kSetCharAttrRankRva),     {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x44, 0x89, 0xC6, 0x89, 0xD7, 0xE8}},
    {"kGetPedAttrRankRva",      uint32_t(kGetPedAttrRankRva),      {0x48, 0x83, 0xEC, 0x28, 0xE8, 0x17, 0x00, 0x00, 0x00, 0x48, 0x85, 0xC0}},
    {"kSetPedAttrBaseRankRva",  uint32_t(kSetPedAttrBaseRankRva),  {0xE9, 0xFB, 0xB6, 0xCA, 0xFC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC}},
    {"kStatIdIsValidRva",       uint32_t(kStatIdIsValidRva),       {0x56, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x8D, 0x74, 0x24, 0x24, 0x48, 0x89}},
    {"kStatIdGetIntRva",        uint32_t(kStatIdGetIntRva),        {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x40, 0x48, 0x8D, 0x7C, 0x24, 0x24}},
    {"kStatIdSetIntRva",        uint32_t(kStatIdSetIntRva),        {0x56, 0x57, 0x48, 0x83, 0xEC, 0x38, 0x48, 0x8D, 0x7C, 0x24, 0x2C, 0x89}},
    {"kEntityCoordsRva",        uint32_t(kEntityCoordsRva),        {0x56, 0x57, 0x48, 0x83, 0xEC, 0x48, 0x48, 0x89, 0xD6, 0x44, 0x89, 0xC2}},
    {"kGetModelInfoByIdxRva",   uint32_t(kGetModelInfoByIdxRva),   {0x81, 0xE1, 0xFF, 0xFF, 0x3F, 0x00, 0x81, 0xF9, 0xFF, 0xFF, 0x3F, 0x00}},
    {"kIsSwitchInProgRva",      uint32_t(kIsSwitchInProgRva),      {0xE9, 0x3B, 0x9E, 0x0F, 0x03, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC}},
    {"kTeleportSwitchRva",      uint32_t(kTeleportSwitchRva),      {0x56, 0x48, 0x83, 0xEC, 0x50, 0x48, 0x85, 0xC9, 0x74, 0x48, 0x48, 0x89}},
    {"kGetSwitchStateRva",      uint32_t(kGetSwitchStateRva),      {0x8B, 0x05, 0xB6, 0x02, 0x25, 0x03, 0xC3, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC}},
    {"kStopSwitchRva",          uint32_t(kStopSwitchRva),          {0x48, 0x83, 0xEC, 0x28, 0xE8, 0xC7, 0x12, 0xD7, 0x00, 0x84, 0xC0, 0x74}},
    {"kGetActiveOutfitSlotRva", uint32_t(kGetActiveOutfitSlotRva), {0x41, 0x56, 0x56, 0x57, 0x53, 0x44, 0x0F, 0xB7, 0x15, 0x6B, 0x12, 0xE0}},
    {"kResolveLookInvRva",      uint32_t(kResolveLookInvRva),      {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x48, 0x8D, 0x3D, 0x6B, 0x29, 0x75}},
    {"kEquipSavedOutfitRva",    uint32_t(kEquipSavedOutfitRva),    {0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x81, 0xEC, 0x88}},
    {"kSetActiveOutfitSlotRva", uint32_t(kSetActiveOutfitSlotRva), {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53}},
    {"kSetOutfitDirtyFlagRva",  uint32_t(kSetOutfitDirtyFlagRva),  {0x56, 0x57, 0x44, 0x0F, 0xB7, 0x05, 0x3E, 0x9E, 0x13, 0x05, 0x4D, 0x85}},
    {"kIsScreenFadedOutRva",    uint32_t(kIsScreenFadedOutRva),    {0xE9, 0x7B, 0x87, 0xEF, 0x02, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC}},
    {"kIsScreenFadingOutRva",   uint32_t(kIsScreenFadingOutRva),   {0xE9, 0xBB, 0xDE, 0x40, 0xFE, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC}},
    {"kIsPedDeadOrDyingEcsRva", uint32_t(kIsPedDeadOrDyingEcsRva), {0x48, 0x83, 0xEC, 0x28, 0xE8, 0x17, 0x00, 0x00, 0x00, 0x83, 0xC0, 0xFB}},
    {"kIsCollisionOutsideRva",  uint32_t(kIsCollisionOutsideRva),  {0x48, 0x83, 0xEC, 0x38, 0xC5, 0xF8, 0x28, 0x01, 0x48, 0x8D, 0x4C, 0x24}},
    {"kIsGameplayCamRenderRva",      uint32_t(kIsGameplayCamRenderRva),      {0x48, 0x83, 0xEC, 0x28, 0xE8, 0x27, 0x60, 0xFE, 0x02, 0x48, 0x89, 0xC1}},
    {"kSetMissionFlagInnerRva",      uint32_t(kSetMissionFlagInnerRva),      {0x88, 0x0D, 0xD2, 0x26, 0xA6, 0x05, 0xC3, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC}},
    {"kPlayerPedIdInnerRva",         uint32_t(kPlayerPedIdInnerRva),         {0xC5, 0xF8, 0x57, 0xC0, 0x48, 0x89, 0xCA, 0xC5, 0xF8, 0x11, 0x01, 0x48}},
    {"kGetCurrentPedWeaponInnerRva", uint32_t(kGetCurrentPedWeaponInnerRva), {0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83}},
    {"kSetPedInfiniteAmmoInnerRva",  uint32_t(kSetPedInfiniteAmmoInnerRva),  {0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x38, 0x48, 0x8B, 0x01, 0x48}},
    {"kGetPedInfiniteAmmoInnerRva",  uint32_t(kGetPedInfiniteAmmoInnerRva),  {0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x38, 0x48, 0x8B, 0x01}},
    {"kGetPedAmmoTypeInnerRva",      uint32_t(kGetPedAmmoTypeInnerRva),      {0x56, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x8B, 0x01, 0x48, 0x8B, 0x49, 0x08}},
    {"kGetMaxAmmoInnerRva",          uint32_t(kGetMaxAmmoInnerRva),          {0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x81, 0xEC, 0xF8, 0x01, 0x00, 0x00}},
    {"kSetPedAmmoByTypeInnerRva",    uint32_t(kSetPedAmmoByTypeInnerRva),    {0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x38, 0x48, 0x8B, 0x01}},
    {"kCrimGetScoreInnerRva",        uint32_t(kCrimGetScoreInnerRva),        {0x48, 0x83, 0xEC, 0x28, 0xE8, 0x87, 0x09, 0x62, 0xFD, 0x48, 0x85, 0xC0}},
    {"kCrimSetScoreInnerRva",        uint32_t(kCrimSetScoreInnerRva),        {0x48, 0x83, 0xEC, 0x38, 0xC5, 0xF8, 0x29, 0x74, 0x24, 0x20, 0xC5, 0xF8}},
    {"kCrimGetProfileInnerRva",      uint32_t(kCrimGetProfileInnerRva),      {0x48, 0x83, 0xEC, 0x28, 0xE8, 0x57, 0x09, 0x62, 0xFD, 0x48, 0x85, 0xC0}},
    {"kCrimGetConditionInnerRva",    uint32_t(kCrimGetConditionInnerRva),    {0x48, 0x83, 0xEC, 0x28, 0xE8, 0x27, 0x09, 0x62, 0xFD, 0x48, 0x85, 0xC0}},
    {"kCrimSetConditionInnerRva",    uint32_t(kCrimSetConditionInnerRva),    {0x56, 0x48, 0x83, 0xEC, 0x20, 0x89, 0xD6, 0xE8, 0x34, 0x70, 0x62, 0xFD}},
    {"kRelGetInnerRva",              uint32_t(kRelGetInnerRva),              {0x48, 0x8B, 0x05, 0x11, 0x33, 0xA3, 0x04, 0x48, 0x85, 0xC0, 0x74, 0x09}},
    {"kRelSetInnerRva",              uint32_t(kRelSetInnerRva),              {0xE9, 0x0B, 0x1E, 0x34, 0xFE, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC}},
    {"kRelSetGradeInnerRva",         uint32_t(kRelSetGradeInnerRva),         {0xE9, 0xBB, 0x37, 0x34, 0xFE, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC}},
    {"kNatArmourProfileRva",         uint32_t(kNatArmourProfileRva),         {0x56, 0x48, 0x83, 0xEC, 0x30, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89, 0xCE}},
    {"kNatSetInfAmmoClipRva",        uint32_t(kNatSetInfAmmoClipRva),        {0x56, 0x57, 0x48, 0x83, 0xEC, 0x38, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatGetWantedLevelRva",        uint32_t(kNatGetWantedLevelRva),        {0x56, 0x48, 0x83, 0xEC, 0x30, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89, 0xCE}},
    {"kNatClearWantedLevelRva",      uint32_t(kNatClearWantedLevelRva),      {0x56, 0x48, 0x83, 0xEC, 0x30, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89, 0xCE}},
    {"kNatSetMaxWantedRva",          uint32_t(kNatSetMaxWantedRva),          {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatGetMaxWantedRva",          uint32_t(kNatGetMaxWantedRva),          {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatSetMaxWanted2Rva",         uint32_t(kNatSetMaxWanted2Rva),         {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatDisableWantedRva",         uint32_t(kNatDisableWantedRva),         {0x56, 0x48, 0x83, 0xEC, 0x30, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89, 0xCE}},
    {"kNatRaiseWantedRva",           uint32_t(kNatRaiseWantedRva),           {0x56, 0x48, 0x83, 0xEC, 0x30, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89, 0xCE}},
    {"kNatPoliceIgnoreRva",          uint32_t(kNatPoliceIgnoreRva),          {0x56, 0x48, 0x83, 0xEC, 0x30, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89, 0xCE}},
    {"kNatEveryoneIgnoreRva",        uint32_t(kNatEveryoneIgnoreRva),        {0x56, 0x48, 0x83, 0xEC, 0x30, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89, 0xCE}},
    {"kNatBlockAmbientRva",          uint32_t(kNatBlockAmbientRva),          {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatNoShockingRva",            uint32_t(kNatNoShockingRva),            {0x56, 0x48, 0x83, 0xEC, 0x20, 0x83, 0x79, 0x10, 0x00, 0x78, 0x21, 0x48}},
    {"kNatSetCanRagdollRva",         uint32_t(kNatSetCanRagdollRva),         {0x56, 0x48, 0x83, 0xEC, 0x30, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89, 0xCE}},
    {"kNatSetCanRagdollImpactRva",   uint32_t(kNatSetCanRagdollImpactRva),   {0x56, 0x48, 0x83, 0xEC, 0x30, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89, 0xCE}},
    {"kNatSetRagdollBlockRva",       uint32_t(kNatSetRagdollBlockRva),       {0x56, 0x57, 0x48, 0x83, 0xEC, 0x38, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatClearRagdollBlockRva",     uint32_t(kNatClearRagdollBlockRva),     {0x56, 0x48, 0x83, 0xEC, 0x30, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89, 0xCE}},
    {"kNatSetKnockedOffVehRva",      uint32_t(kNatSetKnockedOffVehRva),      {0x56, 0x48, 0x83, 0xEC, 0x30, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89, 0xCE}},
    {"kNatSetMoveRateRva",           uint32_t(kNatSetMoveRateRva),           {0x56, 0x48, 0x83, 0xEC, 0x40, 0xC5, 0xF8, 0x29, 0x74, 0x24, 0x30, 0x83}},
    {"kNatGetSpeedVecRva",           uint32_t(kNatGetSpeedVecRva),           {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x40, 0x83, 0x79, 0x10, 0x00, 0x48}},
    {"kNatGetForwardVecRva",         uint32_t(kNatGetForwardVecRva),         {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x40, 0x83, 0x79, 0x10, 0x00, 0x48}},
    {"kNatIsEntityInAirRva",         uint32_t(kNatIsEntityInAirRva),         {0x56, 0x57, 0x48, 0x83, 0xEC, 0x38, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatIsPedJumpingRva",          uint32_t(kNatIsPedJumpingRva),          {0x56, 0x48, 0x83, 0xEC, 0x30, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89, 0xCE}},
    {"kNatIsPedOnFootRva",           uint32_t(kNatIsPedOnFootRva),           {0x56, 0x48, 0x83, 0xEC, 0x30, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89, 0xCE}},
    {"kNatIsPedRagdollRva",          uint32_t(kNatIsPedRagdollRva),          {0x56, 0x57, 0x48, 0x83, 0xEC, 0x38, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatIsPedSwimmingRva",         uint32_t(kNatIsPedSwimmingRva),         {0x56, 0x48, 0x83, 0xEC, 0x30, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89, 0xCE}},
    {"kNatIsPedClimbingRva",         uint32_t(kNatIsPedClimbingRva),         {0x56, 0x48, 0x83, 0xEC, 0x30, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89, 0xCE}},
    {"kNatIsPedSprintingRva",        uint32_t(kNatIsPedSprintingRva),        {0x56, 0x48, 0x83, 0xEC, 0x30, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89, 0xCE}},
    {"kNatIsPedRunningRva",          uint32_t(kNatIsPedRunningRva),          {0x56, 0x48, 0x83, 0xEC, 0x30, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89, 0xCE}},
    {"kNatIsPedWalkingRva",          uint32_t(kNatIsPedWalkingRva),          {0x56, 0x48, 0x83, 0xEC, 0x30, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89, 0xCE}},
    {"kNatSetEntityVelRva",          uint32_t(kNatSetEntityVelRva),          {0x56, 0x57, 0x48, 0x83, 0xEC, 0x48, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatApplyForceRva",            uint32_t(kNatApplyForceRva),            {0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x81, 0xEC, 0x80, 0x00, 0x00}},
    {"kNatClearTasksImmRva",         uint32_t(kNatClearTasksImmRva),         {0x56, 0x57, 0x48, 0x83, 0xEC, 0x38, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatGetSecondaryPedRva",       uint32_t(kNatGetSecondaryPedRva),       {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x83, 0x79, 0x10, 0x00, 0x48}},
    {"kNatDoesEntityExistRva",       uint32_t(kNatDoesEntityExistRva),       {0x56, 0x57, 0x48, 0x83, 0xEC, 0x38, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatIsEntityDeadRva",          uint32_t(kNatIsEntityDeadRva),          {0x56, 0x57, 0x48, 0x83, 0xEC, 0x38, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatGetEntityCoordsRva",       uint32_t(kNatGetEntityCoordsRva),       {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x40, 0x83, 0x79, 0x10, 0x00, 0x48}},
    {"kNatGetEntityHeadingRva",      uint32_t(kNatGetEntityHeadingRva),      {0x56, 0x48, 0x83, 0xEC, 0x30, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89, 0xCE}},
    {"kNatSetEntityCoordsNoOffRva",  uint32_t(kNatSetEntityCoordsNoOffRva),  {0x56, 0x57, 0x48, 0x83, 0xEC, 0x58, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatSetEntityHeadingRva",      uint32_t(kNatSetEntityHeadingRva),      {0x56, 0x57, 0x48, 0x83, 0xEC, 0x38, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatFreezeEntityRva",          uint32_t(kNatFreezeEntityRva),          {0x56, 0x57, 0x48, 0x83, 0xEC, 0x38, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatSetEntityVisibleRva",      uint32_t(kNatSetEntityVisibleRva),      {0x56, 0x57, 0x48, 0x83, 0xEC, 0x38, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatGetPersCharRva",           uint32_t(kNatGetPersCharRva),           {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x83, 0x79, 0x10, 0x00, 0x48}},
    {"kNatGetPersCharPedRva",        uint32_t(kNatGetPersCharPedRva),        {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x40, 0x83, 0x79, 0x10, 0x00, 0x48}},
    {"kNatChangePlayerPedRva",       uint32_t(kNatChangePlayerPedRva),       {0x56, 0x57, 0x48, 0x83, 0xEC, 0x48, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kScriptCallRva",               uint32_t(kScriptCallRva),               {0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83}},
    {"kLookResolvePedRva",           uint32_t(kLookResolvePedRva),           {0x56, 0x48, 0x83, 0xEC, 0x20, 0xE8, 0x86, 0x8F, 0x1C, 0xFB, 0x48, 0x85}},
    {"kLookModelInfoRva",            uint32_t(kLookModelInfoRva),            {0x56, 0x57, 0x55, 0x53, 0x48, 0x85, 0xC9, 0x74, 0x4B, 0x44, 0x8B, 0x15}},
    {"kLookDefaultLookRva",          uint32_t(kLookDefaultLookRva),          {0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x28, 0x48, 0x89, 0xCE, 0xC7}},
    {"kLookRequestAssetRva",         uint32_t(kLookRequestAssetRva),         {0x56, 0x57, 0x48, 0x83, 0xEC, 0x78, 0x4C, 0x89, 0xC8, 0x4C, 0x8B, 0x8C}},
    {"kLookIsResidentRva",           uint32_t(kLookIsResidentRva),           {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x48, 0x89, 0xCE, 0x48, 0x8D, 0x7C}},
    {"kLookOutfitRecordRva",         uint32_t(kLookOutfitRecordRva),         {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x8D, 0x74, 0x24, 0x28}},
    {"kLookDirectEquipRva",          uint32_t(kLookDirectEquipRva),          {0x56, 0x57, 0x53, 0x48, 0x81, 0xEC, 0x90, 0x00, 0x00, 0x00, 0x48, 0x8B}},
};

struct alignas(16) Vec4 { float x, y, z, w; };
static_assert(sizeof(Vec4) == 16);

struct alignas(16) SwitchReq {
    Vec4 from;
    Vec4 to;
    uint64_t model;
    uint64_t unused;
    uint32_t heading;
    uint32_t indoors;
    uint64_t end;
};
static_assert(sizeof(SwitchReq) == 64);

struct SkillVal { int32_t level, points, sessions; };
struct PhysiqueRecord {
    uint32_t character;
    int32_t body, weight, weight_points;
    float weight_change;
    SkillVal strength, cardio;
    int32_t focus_level, focus_points, update_stamp;
};
static_assert(sizeof(SkillVal) == 12 && offsetof(PhysiqueRecord, strength) == 0x14 && offsetof(PhysiqueRecord, focus_level) == 0x2C);

struct VmArena {
    uintptr_t base = 0, size = 0, map_type = 0;
    bool contains(uintptr_t p, size_t n) const { return p >= base && n <= size && (p - base) <= (size - n); }
};
struct VmMapHeader { uintptr_t type; uint32_t count, capacity; uintptr_t stride, flags, descriptor; };
struct VmMapEntry { uint64_t bucket, key; uintptr_t owner; };
struct VmOwner { uint8_t prefix[12]; uint32_t character, index, scope; uint8_t other[56]; uintptr_t physique; };
using nat::ScriptEntity;
using nat::NatVec3;

struct VmEvent { uint32_t value, kind; };
// Full 32-bit look_inv_handle (low 16 = pool index, high 16 = generation checked at 0x1427724B4)!
struct SavedOutfitSlot { uint32_t slot_hash; uint32_t look_inv_handle; uint32_t wardrobe_name; uint32_t flag; };
static_assert(sizeof(SavedOutfitSlot) == 16);
struct PopulatedSavedSlot { uint32_t slot_hash = 0, wardrobe_name = 0, garment_count = 0; int display_index = 0; };

using GetPlayerCharHashFn   = uint32_t(__fastcall*)(uint8_t);
using GetEntityHealthFltFn  = void(__fastcall*)(uintptr_t, float*, float*);
using GetEntityMaxHealthFn  = int(__fastcall*)(uintptr_t);
using SetPedHealthFn        = void(__fastcall*)(uintptr_t, int, const uint64_t*, uint8_t);
using GetPedDamageFlagsFn   = uintptr_t(__fastcall*)(uintptr_t);
using InvincibleFlagFn      = void(__fastcall*)(uintptr_t, uint32_t, uint32_t);
using SetEntityInvincFBFn   = void(__fastcall*)(uintptr_t, uint8_t);
using SetEntityDamageFlagFn = void(__fastcall*)(uintptr_t, uint32_t, uint8_t);
using GetPedVitalMaxFn      = float(__fastcall*)(uintptr_t, int);
using SetPedVitalFn         = void(__fastcall*)(uintptr_t, float, int);
using RestorePedStaminaFn   = void(__fastcall*)(uintptr_t, float);
using ClearPedSimpleFn      = void(__fastcall*)(uintptr_t);
using IsSpecAbilEnabledFn   = uint8_t(__fastcall*)(uintptr_t, int);
using GetSpecAbilAmountFn   = float(__fastcall*)(uintptr_t, int);
using ChargeSpecAbilFn      = void(__fastcall*)(uintptr_t, int, float, uint8_t, uint8_t);
using GetCharIdFn           = void(__fastcall*)(int32_t*, uint32_t);
using GetCharAttrRankFn     = int(__fastcall*)(int, int);
using SetCharAttrRankFn     = void(__fastcall*)(int, int, int);
using GetPedAttrRankFn      = int(__fastcall*)(uintptr_t, int);
using SetPedAttrBaseRankFn  = void(__fastcall*)(uintptr_t, int, int);
using StatIdIsValidFn       = uint8_t(__fastcall*)(const uint32_t*);
using StatIdGetIntFn        = uint8_t(__fastcall*)(const uint32_t*, int64_t*);
using StatIdSetIntFn        = uint8_t(__fastcall*)(const uint32_t*, int32_t);
using EntityCoordsFn        = void(__fastcall*)(uintptr_t, Vec4*, uint8_t);
using GetModelInfoByIdxFn   = uintptr_t(__fastcall*)(uint32_t);
using BoolNoArgFn           = uint8_t(__fastcall*)();
using TeleportSwitchFn      = void(__fastcall*)(const SwitchReq*);
using GetSwitchStateFn      = int(__fastcall*)();
using StopSwitchFn          = void(__fastcall*)();
using GetActiveOutfitSlotFn = void(__fastcall*)(uint32_t*, uint32_t, uint8_t);
using ResolveLookInvFn      = uintptr_t(__fastcall*)(uint32_t);
using EquipSavedOutfitFn    = void(__fastcall*)(uint32_t, uint32_t, uint8_t, uint8_t);
using SetActiveOutfitSlotFn = void(__fastcall*)(uint32_t, uint32_t, uint8_t, uint8_t);
using SetOutfitDirtyFlagFn  = void(__fastcall*)(uint32_t, uint8_t);
using IsPedDeadEcsFn        = uint8_t(__fastcall*)(uint32_t);
using IsCollisionOutsideFn  = uint8_t(__fastcall*)(const Vec4*);
using PlayerPedIdFn         = void(__fastcall*)(ScriptEntity*);
using GetCurrentPedWeaponFn = uint8_t(__fastcall*)(const ScriptEntity*, uint32_t*, int, uint8_t);
using SetPedInfAmmoFn       = void(__fastcall*)(const ScriptEntity*, uint8_t, uint32_t);
using GetPedInfAmmoFn       = uint8_t(__fastcall*)(const ScriptEntity*, uint32_t);
using GetPedAmmoTypeFn      = uint32_t(__fastcall*)(const ScriptEntity*, uint32_t);
using GetMaxAmmoFn          = uint8_t(__fastcall*)(uintptr_t, int*, uint32_t);
using SetPedAmmoByTypeFn    = void(__fastcall*)(const ScriptEntity*, uint32_t, int, uint32_t);
using CrimGetScoreFn        = float(__fastcall*)(uint32_t);
using CrimSetScoreFn        = void(__fastcall*)(uint32_t, float);
using CrimGetIntFn          = int(__fastcall*)(uint32_t);
using CrimSetIntFn          = void(__fastcall*)(uint32_t, int);
using RelGetFn              = float(__fastcall*)();
using RelSetFn              = void(__fastcall*)(int, int);
using RelSetGradeFn         = void(__fastcall*)(int);

uintptr_t g_base = 0;
bool g_bound = false;
std::atomic<bool> g_always_max_health{false};
std::atomic<bool> g_inf_focus_stamina{false};
std::atomic<bool> g_no_reload{false};
std::atomic<bool> g_no_ragdoll{false};
std::atomic<bool> g_no_bike_ejection{false};
std::atomic<bool> g_never_wanted{false};
std::atomic<bool> g_police_ignore{false};
std::atomic<bool> g_everyone_ignore{false};
std::atomic<int>  g_run_speed_idx{0};
std::atomic<int>  g_super_jump_idx{0};
std::atomic<int>  g_fitness_preset{kDefaultFitnessPreset};
std::atomic<int>  g_fatness_tier{0};
std::atomic<bool> g_switch_watching{false};
std::atomic<ULONGLONG> g_switch_start_ms{0};
ULONGLONG g_last_focus_tick_ms  = 0;
ULONGLONG g_last_ammo_tick_ms   = 0;
ULONGLONG g_last_slow_tick_ms   = 0;
ULONGLONG g_last_fast_tick_ms   = 0;
bool      g_six_star_cap        = false;

// Non-blocking Clear Wanted hold state (zero Sleep!)
std::atomic<bool> g_clear_wanted_active{false};
ULONGLONG g_clear_wanted_until_ms = 0;
int       g_clear_wanted_prev_cap = 5;

// Non-blocking Swap Character state (zero Sleep!)
struct PendingSwap {
    bool active = false;
    ScriptEntity from{};
    ScriptEntity target{};
    NatVec3 spot{};
    float heading = 0.0f;
    ULONGLONG due_ms = 0;
    int phase = 0; // 1 = ready to call ChangePlayerPed, 2 = settle & swap positions
};
PendingSwap g_swap_pending{};
std::atomic<bool> g_swap_pending_flag{false};

// Super Jump runtime state
struct JumpState {
    bool active = false;
    bool lifted = false;
    float in_air = 0.0f;
    float landed = 0.0f;
    float top_z = 0.0f;
    ScriptEntity ent{};
};
JumpState g_jump{};

// Run speed integral controller state
struct RunBoostState {
    float integ = 0.0f;
    float ramp = 0.0f;
    float ground_spd = 0.0f;
    float since_push = 99.0f;
};
RunBoostState g_run_boost{};

// Per-weapon infinite ammo list (accessed on script thread under dispatch)
std::vector<uint32_t> g_inf_ammo_weapons;
std::atomic<int> g_inf_ammo_count{0};

// Deferred non-blocking Relationship grade setter (250 ms after RelSet, zero Sleep!)
struct PendingRelGrade {
    bool active = false;
    int points = 0;
    uintptr_t obj = 0;
    ULONGLONG due_ms = 0;
};
PendingRelGrade g_rel_pending{};
std::atomic<bool> g_rel_pending_flag{false};

uint32_t g_last_picked_outfit_slot = 0;
uint32_t g_last_picked_appear_slot = 0;
uint64_t g_outfit_rng_counter = 0;
uint32_t g_last_logged_outfit_char = 0;
int      g_last_logged_outfit_cnt  = -1;

// MetaPed DefaultLook non-blocking streaming state (zero Sleep!)
struct LookDelegate { const void* ctx; uint64_t invoke, copy, destroy; };
static_assert(sizeof(LookDelegate) == 32);
struct KnownLooks { uint32_t number = 0, filed = 0; std::vector<uint32_t> ids; };
std::map<uintptr_t, KnownLooks> g_known_looks;
int      g_last_look_idx = -1;
bool     g_looks_faulted = false;
bool     g_wardrobe_vm_uncertain = false;

struct PendingLookEquip {
    bool active = false;
    ScriptEntity ped_ent{};
    uintptr_t model_record = 0;
    alignas(16) uint8_t key[16]{};
    int look_idx = 0;
    int total_looks = 0;
    ULONGLONG start_ms = 0;
    ULONGLONG next_ask_ms = 0;
    ULONGLONG next_try_ms = 0;
};
PendingLookEquip g_pending_look{};
std::atomic<bool> g_pending_look_flag{false};

std::filesystem::path g_state_path;
FitnessSnapshot g_undo[2]{};

void refresh_script_tick_need() {
    bool need_p = needs_script_tick();
    bool need_v = vehicles::needs_script_tick();
    bool need_w = weapons::needs_script_tick();
    dispatch::set_fast_tick(needs_fast_tick() || weapons::needs_fast_tick());
    dispatch::set_tick_active(need_p || need_v || need_w);
}

void persist_now() {
    if (g_state_path.empty()) return;
    save_state_file(g_state_path,
                    g_always_max_health.load(std::memory_order_relaxed),
                    g_inf_focus_stamina.load(std::memory_order_relaxed),
                    g_no_reload.load(std::memory_order_relaxed),
                    g_never_wanted.load(std::memory_order_relaxed),
                    g_no_ragdoll.load(std::memory_order_relaxed),
                    g_no_bike_ejection.load(std::memory_order_relaxed),
                    g_fitness_preset.load(std::memory_order_relaxed),
                    g_fatness_tier.load(std::memory_order_relaxed),
                    g_undo);
}

bool rpm_copy(uintptr_t addr, void* dst, size_t n) {
    if (addr < 0x10000u || !n) return false;
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(addr), dst, n, &got) && got == n;
}

bool wpm_replace(uintptr_t addr, const void* expected, const void* desired, size_t n) {
    if (addr < 0x10000u || !n || n > 32) return false;
    uint8_t cur[32]{};
    SIZE_T got = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(addr), cur, n, &got) || got != n) return false;
    if (std::memcmp(cur, expected, n) != 0) return false;
    SIZE_T wrote = 0;
    return WriteProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(addr), desired, n, &wrote) && wrote == n;
}

uintptr_t get_local_ped() {
    if (!g_bound) return 0;
    uintptr_t ped = 0;
    if (!rpm_copy(g_base + kInfoRva, &ped, sizeof(ped)) || ped < 0x10000u) return 0;
    uint8_t etype = 0;
    if (!rpm_copy(ped + 0x30, &etype, 1) || etype != 3) return 0;
    return ped;
}

bool is_player_in_vehicle() {
    uintptr_t mgr = 0, vt = 0, veh = 0;
    if (!rpm_copy(g_base + kRadioMgrRva, &mgr, sizeof(mgr)) || mgr < 0x10000u) return false;
    if (!rpm_copy(mgr, &vt, sizeof(vt)) || vt != g_base + kRadioVtableRva) return false;
    if (!rpm_copy(mgr + kRadioPlayerVehOff, &veh, sizeof(veh))) return false;
    return veh >= 0x10000u;
}

bool is_mission_flag_on() {
    uint8_t flag = 0;
    return rpm_copy(g_base + kMissionFlagRva, &flag, 1) && flag != 0;
}

bool is_screen_fading_or_out() {
    uint8_t a = 0, b = 0;
    seh::run_guarded([&] {
        a = reinterpret_cast<BoolNoArgFn>(g_base + kIsScreenFadedOutRva)();
        b = reinterpret_cast<BoolNoArgFn>(g_base + kIsScreenFadingOutRva)();
    });
    return a != 0 || b != 0;
}

bool is_gameplay_cam_active() {
    uint8_t ok = 1;
    seh::run_guarded([&] { ok = reinterpret_cast<BoolNoArgFn>(g_base + kIsGameplayCamRenderRva)(); });
    return ok != 0;
}

bool is_ped_dead_or_dying(uintptr_t ped) {
    uint32_t ecs = 0;
    if (!rpm_copy(ped + 0x9C, &ecs, sizeof(ecs)) || !ecs) return false;
    uint8_t dead = 0;
    seh::run_guarded([&] { dead = reinterpret_cast<IsPedDeadEcsFn>(g_base + kIsPedDeadOrDyingEcsRva)(ecs); });
    return dead != 0;
}

bool is_position_outside(const Vec4& pos) {
    uint8_t outside = 1;
    alignas(16) Vec4 aligned = pos;
    seh::run_guarded([&] { outside = reinterpret_cast<IsCollisionOutsideFn>(g_base + kIsCollisionOutsideRva)(&aligned); });
    return outside != 0;
}

uint32_t get_active_char_hash() {
    uint32_t h = 0;
    seh::run_guarded([&] { h = reinterpret_cast<GetPlayerCharHashFn>(g_base + kGetPlayerCharHashRva)(0); });
    return h;
}

int char_hash_to_who(uint32_t h) {
    if (h == kJasonHash) return 0;
    if (h == kLuciaHash) return 1;
    return -1;
}

const char* who_name(int who) { return who == 0 ? "Jason" : who == 1 ? "Lucia" : "Player"; }

int read_ped_health_int(uintptr_t ped) {
    float hp = 0.0f, extra = 0.0f;
    if (!seh::run_guarded([&] { reinterpret_cast<GetEntityHealthFltFn>(g_base + kGetEntityHealthFltRva)(ped, &hp, &extra); })) return -1;
    if (!std::isfinite(hp)) return -1;
    return (hp > 0.0f && hp < 1.0f) ? 1 : static_cast<int>(hp);
}

int read_ped_max_health_int(uintptr_t ped) {
    int mx = 0;
    if (!seh::run_guarded([&] { mx = reinterpret_cast<GetEntityMaxHealthFn>(g_base + kGetEntityMaxHealthRva)(ped); })) return -1;
    return mx;
}

void fill_ped_health_and_vitals(uintptr_t ped, bool clean_ped) {
    int mx = read_ped_max_health_int(ped);
    if (mx > 0) {
        alignas(16) uint64_t zero_killer[2] = {0, 0};
        seh::run_guarded([&] { reinterpret_cast<SetPedHealthFn>(g_base + kSetPedHealthRva)(ped, mx, zero_killer, 0); });
    }
    auto get_vmax = reinterpret_cast<GetPedVitalMaxFn>(g_base + kGetPedVitalMaxRva);
    auto set_v    = reinterpret_cast<SetPedVitalFn>(g_base + kSetPedVitalRva);
    for (int slot = 0; slot < 6; ++slot) {
        float vmax = 0.0f;
        if (seh::run_guarded([&] { vmax = get_vmax(ped, slot); }) && std::isfinite(vmax) && vmax > 0.0f) {
            seh::run_guarded([&] { set_v(ped, vmax, slot); });
        }
    }
    seh::run_guarded([&] { reinterpret_cast<RestorePedStaminaFn>(g_base + kRestorePedStaminaRva)(ped, 100.0f); });
    if (clean_ped) {
        seh::run_guarded([&] { reinterpret_cast<ClearPedSimpleFn>(g_base + kClearPedBloodRva)(ped); });
        seh::run_guarded([&] { reinterpret_cast<ClearPedSimpleFn>(g_base + kClearPedWetnessRva)(ped); });
    }
}

void apply_invincible_flags(uintptr_t ped, bool on) {
    seh::run_guarded([&] {
        uintptr_t dmg = reinterpret_cast<GetPedDamageFlagsFn>(g_base + kGetPedDamageFlagsRva)(ped);
        if (dmg >= 0x10000u) {
            if (on) reinterpret_cast<InvincibleFlagFn>(g_base + kSetInvincibleFlagRva)(dmg + 0x10, 1u, kInvincHash);
            else    reinterpret_cast<InvincibleFlagFn>(g_base + kClearInvincibleFlagRva)(dmg + 0x10, 1u, kInvincHash);
        } else {
            reinterpret_cast<SetEntityInvincFBFn>(g_base + kSetEntityInvincFBRva)(ped, on ? 1u : 0u);
        }
        reinterpret_cast<SetEntityDamageFlagFn>(g_base + kSetEntityDamageFlagRva)(ped, 4u, on ? 1u : 0u);
    });
}

int get_character_id(uint32_t char_hash) {
    int32_t id = -1;
    seh::run_guarded([&] { reinterpret_cast<GetCharIdFn>(g_base + kGetCharIdRva)(&id, char_hash); });
    return id;
}

int get_char_attr(int char_id, int attr) {
    int v = -1;
    seh::run_guarded([&] { v = reinterpret_cast<GetCharAttrRankFn>(g_base + kGetCharAttrRankRva)(char_id, attr); });
    return v;
}

void set_char_and_ped_attr(int char_id, uintptr_t ped, int attr, int rank) {
    if (get_char_attr(char_id, attr) != rank) {
        seh::run_guarded([&] { reinterpret_cast<SetCharAttrRankFn>(g_base + kSetCharAttrRankRva)(char_id, attr, rank); });
    }
    if (ped) {
        int cur_p = -1;
        seh::run_guarded([&] { cur_p = reinterpret_cast<GetPedAttrRankFn>(g_base + kGetPedAttrRankRva)(ped, attr); });
        if (cur_p != rank) {
            seh::run_guarded([&] { reinterpret_cast<SetPedAttrBaseRankFn>(g_base + kSetPedAttrBaseRankRva)(ped, attr, rank); });
        }
    }
}

void sync_training_stat(int who, uint32_t skill_hash, int level) {
    alignas(16) uint32_t stat_id[4] = {0x29BF0DEEu, skill_hash, who == 0 ? kJasonScope : kLuciaScope, ~0u};
    uint8_t valid = 0;
    if (!seh::run_guarded([&] { valid = reinterpret_cast<StatIdIsValidFn>(g_base + kStatIdIsValidRva)(stat_id); }) || !valid) return;
    alignas(16) int64_t old_val = -1;
    uint8_t got = 0;
    if (seh::run_guarded([&] { got = reinterpret_cast<StatIdGetIntFn>(g_base + kStatIdGetIntRva)(stat_id, &old_val); }) && got && int(old_val) != level) {
        seh::run_guarded([&] { reinterpret_cast<StatIdSetIntFn>(g_base + kStatIdSetIntRva)(stat_id, level); });
    }
}

void top_up_focus_on_script(uintptr_t ped) {
    uint8_t en = 0;
    if (!seh::run_guarded([&] { en = reinterpret_cast<IsSpecAbilEnabledFn>(g_base + kIsSpecAbilEnabledRva)(ped, 0); }) || !en) return;
    float cur = 0.0f;
    auto get_amt = reinterpret_cast<GetSpecAbilAmountFn>(g_base + kGetSpecAbilAmountRva);
    auto charge  = reinterpret_cast<ChargeSpecAbilFn>(g_base + kChargeSpecAbilRva);
    seh::run_guarded([&] { cur = get_amt(ped, 0); });
    for (int i = 0; i < 16; ++i) {
        float prev = cur;
        if (!seh::run_guarded([&] { charge(ped, 0, 100.0f, 1u, 0u); })) break;
        float after = prev;
        if (!seh::run_guarded([&] { after = get_amt(ped, 0); }) || !std::isfinite(after)) break;
        cur = after;
        if (after - prev <= 0.01f) break;
    }
}

VmArena read_vm_arena() {
    uintptr_t base = 0, size = 0;
    if (!rpm_copy(g_base + kVmArenaBaseRva, &base, sizeof(base)) ||
        !rpm_copy(g_base + kVmArenaSizeRva, &size, sizeof(size)) ||
        base < 0x10000u || size < 4096u || size > 64u * 1024u * 1024u || base > UINTPTR_MAX - size) return {};
    const uintptr_t end = base + size;
    for (uintptr_t cursor = base; cursor < end;) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQuery(reinterpret_cast<const void*>(cursor), &mbi, sizeof(mbi)) ||
            mbi.State != MEM_COMMIT ||
            (mbi.Type != MEM_PRIVATE && mbi.Type != MEM_MAPPED) ||
            (mbi.Protect != PAGE_READWRITE && mbi.Protect != PAGE_WRITECOPY)) return {};
        uintptr_t next = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
        if (next <= cursor) return {};
        cursor = next;
    }
    return {base, size, g_base + kVmMapTypeRva};
}

template <typename T>
bool arena_load(const VmArena& a, uintptr_t p, T& out) { return a.contains(p, sizeof(T)) && rpm_copy(p, &out, sizeof(T)); }

bool valid_physique_record(int who, const PhysiqueRecord& r) {
    uint32_t want = (who == 0) ? kJasonHash : kLuciaHash;
    int max_str = (who == 0) ? 3 : 4;
    return r.character == want &&
           r.weight >= 0 && r.weight <= 3 &&
           r.body >= 0 && r.body <= 4 * max_str + 3 &&
           r.strength.level >= 0 && r.strength.level <= max_str && r.strength.points >= 0 && r.strength.sessions >= 0 && r.strength.sessions <= 3 &&
           r.cardio.level >= 0 && r.cardio.level <= 3 && r.cardio.points >= 0 && r.cardio.sessions >= 0 && r.cardio.sessions <= 3 &&
           r.focus_level >= 0 && r.focus_level <= 3 && r.focus_points >= 0;
}

struct LocatedPhysique {
    VmArena arena{};
    uintptr_t owner_addr = 0;
    uintptr_t physique_addr = 0;
    PhysiqueRecord rec{};
    bool found = false;
    bool ambiguous = false;
};

// Always runs on the caller (UI) thread BEFORE script dispatch so the script thread never stalls scanning RAM!
LocatedPhysique locate_physique_once(int who) {
    LocatedPhysique res{};
    VmArena arena = read_vm_arena();
    if (!arena.base) return res;
    res.arena = arena;

    const uint32_t want_char  = (who == 0) ? kJasonHash : kLuciaHash;
    const uint32_t want_scope = (who == 0) ? kJasonScope : kLuciaScope;

    std::vector<uintptr_t> chunk(0x10000 / sizeof(uintptr_t));
    for (uintptr_t off = 0; off < arena.size; off += 0x10000) {
        size_t bytes = std::min<size_t>(0x10000, arena.size - off);
        if (!rpm_copy(arena.base + off, chunk.data(), bytes)) break;
        size_t words = bytes / sizeof(uintptr_t);
        for (size_t i = 0; i < words; ++i) {
            if (chunk[i] != arena.map_type) continue;
            uintptr_t map_addr = arena.base + off + i * sizeof(uintptr_t);
            VmMapHeader h{};
            if (!arena_load(arena, map_addr, h)) continue;
            if (h.type != arena.map_type || h.stride != sizeof(VmMapEntry) ||
                h.count == 0 || h.count > h.capacity || h.capacity > 256) continue;
            if (!arena.contains(map_addr, sizeof(h) + size_t(h.capacity) * sizeof(VmMapEntry))) continue;
            VmMapEntry entries[256]{};
            if (!rpm_copy(map_addr + sizeof(h), entries, size_t(h.capacity) * sizeof(VmMapEntry))) continue;
            for (uint32_t s = 0; s < h.capacity; ++s) {
                if (entries[s].key != want_char) continue;
                VmOwner owner{};
                if (!arena_load(arena, entries[s].owner, owner)) continue;
                if (owner.character != want_char || owner.index != uint32_t(who) || owner.scope != want_scope) continue;
                if (!arena.contains(owner.physique, sizeof(uintptr_t) + sizeof(PhysiqueRecord))) continue;
                PhysiqueRecord rec{};
                if (!arena_load(arena, owner.physique + sizeof(uintptr_t), rec) || !valid_physique_record(who, rec)) continue;
                if (res.found && res.physique_addr != owner.physique) { res.ambiguous = true; return res; }
                res.found = true;
                res.owner_addr = entries[s].owner;
                res.physique_addr = owner.physique;
                res.rec = rec;
            }
        }
    }
    return res;
}

enum class RedressStatus { Failed, Held, Queued };

RedressStatus queue_physique_redress(const LocatedPhysique& loc) {
    uint32_t held = 1;
    if (!arena_load(loc.arena, loc.owner_addr + sizeof(VmOwner), held)) return RedressStatus::Failed;

    uintptr_t list_ptr = 0, arr_ptr = 0;
    uint32_t count = 0, capacity = 0;
    if (!arena_load(loc.arena, loc.physique_addr + 0x70, list_ptr) ||
        !arena_load(loc.arena, list_ptr + 0x08, arr_ptr) ||
        !arena_load(loc.arena, list_ptr + 0x10, count) ||
        !arena_load(loc.arena, arr_ptr + 0x08, capacity) ||
        capacity == 0 || capacity > 64 || count > capacity ||
        !loc.arena.contains(arr_ptr + 0x28, size_t(capacity) * sizeof(VmEvent))) return RedressStatus::Failed;

    constexpr uint32_t kRedressKind = 6;
    int existing = -1;
    for (uint32_t i = 0; i < count; ++i) {
        VmEvent ev{};
        if (!arena_load(loc.arena, arr_ptr + 0x28 + i * sizeof(VmEvent), ev)) return RedressStatus::Failed;
        if (ev.kind == kRedressKind) existing = int(i);
    }
    uint32_t slot = (existing >= 0) ? uint32_t(existing) : count;
    if (slot >= capacity) return RedressStatus::Failed;

    VmEvent old_ev{}, want_ev{0u, kRedressKind};
    uintptr_t item_addr = arr_ptr + 0x28 + slot * sizeof(VmEvent);
    if (!arena_load(loc.arena, item_addr, old_ev)) return RedressStatus::Failed;
    if (!wpm_replace(item_addr, &old_ev, &want_ev, sizeof(want_ev))) return RedressStatus::Failed;
    if (existing < 0) {
        uint32_t new_count = count + 1;
        if (!wpm_replace(list_ptr + 0x10, &count, &new_count, sizeof(new_count))) return RedressStatus::Failed;
    }
    return held ? RedressStatus::Held : RedressStatus::Queued;
}

uint64_t get_ped_model_key(uintptr_t ped) {
    uintptr_t mi = 0, entry = 0;
    uint32_t model_idx = 0;
    if (!rpm_copy(ped + 0x20, &mi, sizeof(mi)) || mi < 0x10000u) return 0;
    if (!rpm_copy(mi + 0x5C, &model_idx, sizeof(model_idx))) return 0;
    if (!seh::run_guarded([&] { entry = reinterpret_cast<GetModelInfoByIdxFn>(g_base + kGetModelInfoByIdxRva)(model_idx); }) || entry < 0x10000u) return 0;
    uint64_t key = 0;
    return rpm_copy(entry + 0x60, &key, sizeof(key)) ? key : 0;
}

// Non-blocking start of in-place body switch on the script thread (watched by on_script_tick — ZERO Sleep!)
bool start_guarded_body_switch(uintptr_t ped, std::string& skip_reason) {
    if (is_screen_fading_or_out()) { skip_reason = "screen fading"; return false; }
    if (is_ped_dead_or_dying(ped)) { skip_reason = "character down"; return false; }
    if (!is_gameplay_cam_active()) { skip_reason = "cutscene active"; return false; }
    if (is_mission_flag_on())      { skip_reason = "mission active"; return false; }
    if (is_player_in_vehicle())    { skip_reason = "in vehicle"; return false; }

    uint8_t busy = 1;
    if (!seh::run_guarded([&] { busy = reinterpret_cast<BoolNoArgFn>(g_base + kIsSwitchInProgRva)(); }) || busy) {
        skip_reason = "switch busy";
        return false;
    }

    Vec4 pos{};
    if (!seh::run_guarded([&] { reinterpret_cast<EntityCoordsFn>(g_base + kEntityCoordsRva)(ped, &pos, 0); })) return false;
    if (!std::isfinite(pos.x) || !std::isfinite(pos.y) || !std::isfinite(pos.z)) return false;

    uint64_t model_key = get_ped_model_key(ped);
    if (!model_key) return false;

    SwitchReq req{};
    req.from    = {pos.x, pos.y, pos.z, 0.0f};
    req.to      = req.from;
    req.model   = model_key;
    req.heading = 0x40E90FDBu;
    req.indoors = is_position_outside(req.from) ? 0u : 1u;

    if (!seh::run_guarded([&] { reinterpret_cast<TeleportSwitchFn>(g_base + kTeleportSwitchRva)(&req); })) return false;

    uint8_t started = 0;
    if (!seh::run_guarded([&] { started = reinterpret_cast<BoolNoArgFn>(g_base + kIsSwitchInProgRva)(); }) || !started) {
        skip_reason = "switch declined";
        return false;
    }

    g_switch_start_ms.store(GetTickCount64(), std::memory_order_relaxed);
    g_switch_watching.store(true, std::memory_order_release);
    refresh_script_tick_need();
    Logger::write("player: in-place body switch started (indoors=%u)", req.indoors);
    return true;
}

std::vector<PopulatedSavedSlot> read_populated_saved_outfits(uint32_t char_hash) {
    std::vector<PopulatedSavedSlot> out;
    if (!g_bound || !char_hash) return out;
    uint16_t char_count = 0;
    uintptr_t char_arr = 0;
    if (!rpm_copy(g_base + kSavedOutfitsCntRva, &char_count, sizeof(char_count)) ||
        !rpm_copy(g_base + kSavedOutfitsArrRva, &char_arr, sizeof(char_arr)) ||
        char_count == 0 || char_count > 16 || char_arr < 0x10000u) return out;

    uintptr_t char_entry = 0;
    for (uint16_t i = 0; i < char_count; ++i) {
        uint32_t h = 0;
        uintptr_t cand = char_arr + size_t(i) * 0x948;
        if (rpm_copy(cand, &h, sizeof(h)) && h == char_hash) { char_entry = cand; break; }
    }
    if (!char_entry) return out;

    uintptr_t slot_arr = 0;
    uint16_t slot_count = 0;
    if (!rpm_copy(char_entry + 0x10, &slot_arr, sizeof(slot_arr)) ||
        !rpm_copy(char_entry + 0x18, &slot_count, sizeof(slot_count)) ||
        slot_arr < 0x10000u || slot_count == 0 || slot_count > 128) return out;

    auto resolve_inv = reinterpret_cast<ResolveLookInvFn>(g_base + kResolveLookInvRva);
    int order_idx = 0;
    for (uint32_t listed_hash : kListedSavedOutfitSlots) {
        ++order_idx;
        for (uint16_t j = 0; j < slot_count; ++j) {
            SavedOutfitSlot sl{};
            if (!rpm_copy(slot_arr + size_t(j) * sizeof(SavedOutfitSlot), &sl, sizeof(sl))) continue;
            if (sl.slot_hash != listed_hash) continue;
            if ((sl.look_inv_handle & 0xFFFFu) == 0xFFFFu) break;
            uintptr_t look_inv = 0;
            if (!seh::run_guarded([&] { look_inv = resolve_inv(sl.look_inv_handle); }) || look_inv < 0x10000u) break;
            uint32_t garment_count = 0;
            if (!rpm_copy(look_inv + 0x04, &garment_count, sizeof(garment_count)) || garment_count > 256) break;
            if (garment_count == 0 && sl.wardrobe_name != kOutfitLabelUndressed) break;
            out.push_back({sl.slot_hash, sl.wardrobe_name, garment_count, order_idx});
            break;
        }
    }
    if (g_last_logged_outfit_char != char_hash || g_last_logged_outfit_cnt != static_cast<int>(out.size())) {
        g_last_logged_outfit_char = char_hash;
        g_last_logged_outfit_cnt = static_cast<int>(out.size());
        Logger::write("player: saved outfits for 0x%08X -> %zu populated (table slots=%u)",
                      char_hash, out.size(), static_cast<unsigned>(slot_count));
    }
    return out;
}

uint32_t get_active_outfit_slot(uint32_t char_hash) {
    uint32_t slot = 0;
    seh::run_guarded([&] { reinterpret_cast<GetActiveOutfitSlotFn>(g_base + kGetActiveOutfitSlotRva)(&slot, char_hash, 0); });
    return slot;
}

ScriptEntity get_player_script_entity() {
    ScriptEntity se{0, 0};
    seh::run_guarded([&] { reinterpret_cast<PlayerPedIdFn>(g_base + kPlayerPedIdInnerRva)(&se); });
    return se;
}

uint32_t get_current_weapon_hash(const ScriptEntity& se) {
    if (!se.a && !se.b) return 0;
    uint32_t w = 0;
    seh::run_guarded([&] { reinterpret_cast<GetCurrentPedWeaponFn>(g_base + kGetCurrentPedWeaponInnerRva)(&se, &w, 0, 0u); });
    return w;
}

bool is_weapon_in_inf_list(uint32_t w) {
    return std::find(g_inf_ammo_weapons.begin(), g_inf_ammo_weapons.end(), w) != g_inf_ammo_weapons.end();
}

void top_up_weapon_ammo(uintptr_t ped, const ScriptEntity& se, uint32_t w) {
    if (!ped || !w || w == kUnarmedWeapon) return;
    uint32_t ammo_type = 0;
    seh::run_guarded([&] { ammo_type = reinterpret_cast<GetPedAmmoTypeFn>(g_base + kGetPedAmmoTypeInnerRva)(&se, w); });
    if (!ammo_type) return;
    int max_ammo = 0;
    seh::run_guarded([&] { reinterpret_cast<GetMaxAmmoFn>(g_base + kGetMaxAmmoInnerRva)(ped, &max_ammo, w); });
    if (max_ammo <= 0) max_ammo = 9999;
    seh::run_guarded([&] { reinterpret_cast<SetPedAmmoByTypeFn>(g_base + kSetPedAmmoByTypeInnerRva)(&se, ammo_type, max_ammo, 0u); });
}

uint32_t crim_key_for_who(int who) { return (who == 1) ? kLuciaCrimKey : kJasonCrimKey; }

int read_criminal_profile_idx(int who, float* out_score = nullptr) {
    if (who < 0 || who > 1) return -1;
    const uint32_t key = crim_key_for_who(who);
    int cond = 0;
    int prof = -1;
    float sc = 0.0f;
    if (!seh::run_guarded([&] {
        cond = reinterpret_cast<CrimGetIntFn>(g_base + kCrimGetConditionInnerRva)(key);
        prof = reinterpret_cast<CrimGetIntFn>(g_base + kCrimGetProfileInnerRva)(key);
        sc   = reinterpret_cast<CrimGetScoreFn>(g_base + kCrimGetScoreInnerRva)(key);
    })) return -1;
    if (out_score) *out_score = std::isfinite(sc) ? sc : 0.0f;
    if (cond == 3) return 4; // Irredeemable
    if (prof == 7) return 0; // Professional
    if (prof == 5) return 1; // Hardened
    if (prof == 4) return 2; // Violent
    if (prof == 2) return 3; // Psycho
    if (!std::isfinite(sc)) return -1;
    return (sc > -11.0f) ? 0 : (sc > -41.0f) ? 1 : (sc > -71.0f) ? 2 : 3;
}

struct RelBounds { int high = 0, low = 0; uint8_t blocked = 0; };

uintptr_t get_rel_object(RelBounds* out_bounds = nullptr) {
    uintptr_t obj = 0;
    if (!rpm_copy(g_base + kRelObjectPtrRva, &obj, sizeof(obj)) || obj < 0x10000u) return 0;
    RelBounds b{};
    if (!rpm_copy(obj + kRelHighOff, &b.high, 4) ||
        !rpm_copy(obj + kRelLowOff, &b.low, 4) ||
        !rpm_copy(obj + kRelBlockedOff, &b.blocked, 1)) return 0;
    if (b.low < 0 || b.high > 100 || b.low > b.high || b.blocked > 1) return 0;
    if (out_bounds) *out_bounds = b;
    return obj;
}

int read_relationship_int() {
    float v = -1.0f;
    if (!seh::run_guarded([&] { v = reinterpret_cast<RelGetFn>(g_base + kRelGetInnerRva)(); })) return -1;
    if (!std::isfinite(v) || v < -0.5f || v > 100.5f) return -1;
    return std::clamp(static_cast<int>(std::lround(v)), 0, 100);
}

bool submit_rel_points(uintptr_t obj, int points) {
    RelBounds old_b{};
    if (!rpm_copy(obj + kRelHighOff, &old_b.high, 4) ||
        !rpm_copy(obj + kRelLowOff, &old_b.low, 4) ||
        !rpm_copy(obj + kRelBlockedOff, &old_b.blocked, 1)) return false;

    int new_high = std::max(old_b.high, points);
    int new_low  = std::min(old_b.low, points);
    uint8_t zero = 0;
    bool ok = seh::run_guarded([&] {
        *reinterpret_cast<int*>(obj + kRelHighOff) = new_high;
        *reinterpret_cast<int*>(obj + kRelLowOff)  = new_low;
        *reinterpret_cast<uint8_t*>(obj + kRelBlockedOff) = zero;
        reinterpret_cast<RelSetFn>(g_base + kRelSetInnerRva)(points, 0);
    });
    // Always restore original bounds & blocked byte immediately
    seh::run_guarded([&] {
        *reinterpret_cast<int*>(obj + kRelHighOff) = old_b.high;
        *reinterpret_cast<int*>(obj + kRelLowOff)  = old_b.low;
        *reinterpret_cast<uint8_t*>(obj + kRelBlockedOff) = old_b.blocked;
    });
    return ok;
}

bool submit_rel_grade(uintptr_t obj, int grade) {
    uint8_t old_blk = 0;
    if (!rpm_copy(obj + kRelBlockedOff, &old_blk, 1)) return false;
    bool ok = seh::run_guarded([&] {
        *reinterpret_cast<uint8_t*>(obj + kRelBlockedOff) = 0;
        reinterpret_cast<RelSetGradeFn>(g_base + kRelSetGradeInnerRva)(grade);
    });
    seh::run_guarded([&] {
        *reinterpret_cast<uint8_t*>(obj + kRelBlockedOff) = old_blk;
    });
    return ok;
}

} // namespace

bool is_listed_saved_outfit_slot(uint32_t slot_hash) {
    for (uint32_t h : kListedSavedOutfitSlots) if (h == slot_hash) return true;
    return false;
}

uint32_t pick_random_saved_slot(const std::vector<uint32_t>& populated_slots,
                                uint32_t active_slot,
                                uint32_t last_picked_slot,
                                uint64_t rng_val) {
    if (populated_slots.empty()) return 0;
    if (populated_slots.size() == 1) return populated_slots[0];
    std::vector<uint32_t> pool;
    pool.reserve(populated_slots.size());
    for (uint32_t s : populated_slots) if (s != active_slot && s != last_picked_slot) pool.push_back(s);
    if (pool.empty()) for (uint32_t s : populated_slots) if (s != active_slot) pool.push_back(s);
    if (pool.empty()) pool = populated_slots;
    return pool[static_cast<size_t>(rng_val % pool.size())];
}

FitnessSpec fitness_spec_for_preset(int who, int preset_idx) {
    int p = std::clamp(preset_idx, 0, kFitnessPresetCount - 1);
    bool lucia = (who == 1);
    switch (p) {
        case 0: return {"Base Lean",          0, 0, 0, 0,  40, 40, 0};
        case 1: return {"Fit Lean",           1, 1, 1, 0,  60, 40, 4};
        case 2: return {"Athletic",           2, 2, 2, 0,  80, 40, 8};
        case 3: return {"Peak Shredded (Max)", lucia ? 4 : 3, 3, 3, 0, 100, 40, lucia ? 16 : 12};
        case 4: return {"Heavy Muscular",     3, 3, 3, 1, lucia ? 90 : 100, 60, 13};
        default: return fitness_spec_for_preset(who, kDefaultFitnessPreset);
    }
}

const char* fitness_preset_label(int preset_idx) {
    return fitness_spec_for_preset(0, preset_idx).label;
}

const char* fatness_tier_label(int tier_idx) {
    static constexpr const char* kLabels[kFatnessTierCount] = {
        "Lean", "Average", "Overweight", "Max Fat"
    };
    return kLabels[std::clamp(tier_idx, 0, kFatnessTierCount - 1)];
}

int fatness_weight_rank(int tier_idx) {
    // GTA VI 1.0.2.1 exact weight attribute ladder: 40 + 20 * tier (40, 60, 80, 100)
    static constexpr int kRanks[kFatnessTierCount] = {40, 60, 80, 100};
    return kRanks[std::clamp(tier_idx, 0, kFatnessTierCount - 1)];
}

const char* max_cap_preset_label(int idx) {
    static constexpr const char* kLabels[kMaxCapPresetCount] = {
        "100 Default", "150", "200", "300", "500", "1000 Max"
    };
    return kLabels[std::clamp(idx, 0, kMaxCapPresetCount - 1)];
}

int max_cap_preset_value(int idx) {
    static constexpr int kVals[kMaxCapPresetCount] = {100, 150, 200, 300, 500, 1000};
    return kVals[std::clamp(idx, 0, kMaxCapPresetCount - 1)];
}

const char* run_speed_preset_label(int idx) {
    static constexpr const char* kLabels[kRunSpeedPresetCount] = {
        "1.0x Normal", "1.5x", "2.0x", "3.0x", "4.0x", "5.0x"
    };
    return kLabels[std::clamp(idx, 0, kRunSpeedPresetCount - 1)];
}

float run_speed_preset_value(int idx) {
    static constexpr float kVals[kRunSpeedPresetCount] = {1.0f, 1.5f, 2.0f, 3.0f, 4.0f, 5.0f};
    return kVals[std::clamp(idx, 0, kRunSpeedPresetCount - 1)];
}

const char* super_jump_preset_label(int idx) {
    static constexpr const char* kLabels[kSuperJumpPresetCount] = {
        "Off", "5 m", "10 m", "20 m", "35 m", "50 m"
    };
    return kLabels[std::clamp(idx, 0, kSuperJumpPresetCount - 1)];
}

float super_jump_preset_value(int idx) {
    static constexpr float kVals[kSuperJumpPresetCount] = {0.0f, 5.0f, 10.0f, 20.0f, 35.0f, 50.0f};
    return kVals[std::clamp(idx, 0, kSuperJumpPresetCount - 1)];
}

const char* criminal_profile_label(int profile_idx) {
    static constexpr const char* kLabels[kCriminalProfileCount] = {
        "Professional", "Hardened", "Violent", "Psycho", "Irredeemable"
    };
    return kLabels[std::clamp(profile_idx, 0, kCriminalProfileCount - 1)];
}

int relationship_grade_for_points(int points) {
    return (points < 21) ? 0 : (points < 61) ? 1 : (points < 86) ? 2 : 3;
}

const char* relationship_tier_label(int points) {
    int p = std::clamp(points, 0, 100);
    if (p < 21) return "Strained";
    if (p < 61) return "Steady";
    if (p < 86) return "Close";
    return "Devoted";
}

bool save_state_file(const std::filesystem::path& path,
                     bool always_max_hp,
                     bool inf_focus_stamina,
                     bool no_reload,
                     bool never_wanted,
                     bool no_ragdoll,
                     bool no_bike_ejection,
                     int fitness_preset,
                     int fatness_tier,
                     const FitnessSnapshot undo[2]) {
    std::ofstream f(path, std::ios::trunc);
    if (!f) return false;
    f << "# GTA VI Mod Menu persisted toggles & fitness undo snapshots\n";
    f << "always_max_health=" << (always_max_hp ? 1 : 0) << "\n";
    f << "infinite_focus_stamina=" << (inf_focus_stamina ? 1 : 0) << "\n";
    f << "no_reload=" << (no_reload ? 1 : 0) << "\n";
    f << "never_wanted=" << (never_wanted ? 1 : 0) << "\n";
    f << "no_ragdoll=" << (no_ragdoll ? 1 : 0) << "\n";
    f << "no_bike_ejection=" << (no_bike_ejection ? 1 : 0) << "\n";
    f << "fitness_preset=" << std::clamp(fitness_preset, 0, kFitnessPresetCount - 1) << "\n";
    f << "fatness_tier=" << std::clamp(fatness_tier, 0, kFatnessTierCount - 1) << "\n";
    const char* pfx[2] = {"jason", "lucia"};
    for (int w = 0; w < 2; ++w) {
        const auto& u = undo[w];
        f << pfx[w] << ".undo_valid=" << (u.valid ? 1 : 0) << "\n";
        if (!u.valid) continue;
        f << pfx[w] << ".body=" << u.body << "\n";
        f << pfx[w] << ".weight=" << u.weight << "\n";
        f << pfx[w] << ".str_level=" << u.str_level << "\n";
        f << pfx[w] << ".str_points=" << u.str_points << "\n";
        f << pfx[w] << ".str_sessions=" << u.str_sessions << "\n";
        f << pfx[w] << ".crd_level=" << u.crd_level << "\n";
        f << pfx[w] << ".crd_points=" << u.crd_points << "\n";
        f << pfx[w] << ".crd_sessions=" << u.crd_sessions << "\n";
        f << pfx[w] << ".foc_level=" << u.foc_level << "\n";
        f << pfx[w] << ".foc_points=" << u.foc_points << "\n";
        f << pfx[w] << ".muscle_rank=" << u.muscle_rank << "\n";
        f << pfx[w] << ".weight_rank=" << u.weight_rank << "\n";
        f << pfx[w] << ".max_health_rank=" << u.max_health_rank << "\n";
        f << pfx[w] << ".max_stamina_rank=" << u.max_stamina_rank << "\n";
    }
    return f.good();
}

bool load_state_file(const std::filesystem::path& path,
                     bool& always_max_hp,
                     bool& inf_focus_stamina,
                     bool& no_reload,
                     bool& never_wanted,
                     bool& no_ragdoll,
                     bool& no_bike_ejection,
                     int& fitness_preset,
                     int& fatness_tier,
                     FitnessSnapshot undo[2]) {
    std::ifstream f(path);
    if (!f) return false;
    auto trim_str = [](std::string s) {
        size_t a = s.find_first_not_of(" \t\r\n");
        if (a == std::string::npos) return std::string{};
        size_t b = s.find_last_not_of(" \t\r\n");
        return s.substr(a, b - a + 1);
    };
    std::string line;
    while (std::getline(f, line)) {
        auto eq = line.find('=');
        if (eq == std::string::npos || line.empty() || line[0] == '#') continue;
        std::string k = trim_str(line.substr(0, eq));
        std::string v = trim_str(line.substr(eq + 1));
        int iv = 0;
        try { iv = std::stoi(v); } catch (...) { continue; }
        if (k == "always_max_health")      { always_max_hp = (iv != 0); continue; }
        if (k == "infinite_focus_stamina") { inf_focus_stamina = (iv != 0); continue; }
        if (k == "no_reload")              { no_reload = (iv != 0); continue; }
        if (k == "never_wanted")           { never_wanted = (iv != 0); continue; }
        if (k == "no_ragdoll")             { no_ragdoll = (iv != 0); continue; }
        if (k == "no_bike_ejection")       { no_bike_ejection = (iv != 0); continue; }
        if (k == "fitness_preset")         { fitness_preset = std::clamp(iv, 0, kFitnessPresetCount - 1); continue; }
        if (k == "fatness_tier")           { fatness_tier = std::clamp(iv, 0, kFatnessTierCount - 1); continue; }
        for (int w = 0; w < 2; ++w) {
            std::string p = (w == 0) ? "jason." : "lucia.";
            if (k.rfind(p, 0) != 0) continue;
            std::string sub = k.substr(p.size());
            auto& u = undo[w];
            if (sub == "undo_valid")        u.valid = (iv != 0);
            else if (sub == "body")         u.body = iv;
            else if (sub == "weight")       u.weight = iv;
            else if (sub == "str_level")    u.str_level = iv;
            else if (sub == "str_points")   u.str_points = iv;
            else if (sub == "str_sessions") u.str_sessions = iv;
            else if (sub == "crd_level")    u.crd_level = iv;
            else if (sub == "crd_points")   u.crd_points = iv;
            else if (sub == "crd_sessions") u.crd_sessions = iv;
            else if (sub == "foc_level")    u.foc_level = iv;
            else if (sub == "foc_points")   u.foc_points = iv;
            else if (sub == "muscle_rank")  u.muscle_rank = iv;
            else if (sub == "weight_rank")  u.weight_rank = iv;
            else if (sub == "max_health_rank")  u.max_health_rank = iv;
            else if (sub == "max_stamina_rank") u.max_stamina_rank = iv;
        }
    }
    return true;
}

void init_persistence(const std::filesystem::path& state_ini_path) {
    g_state_path = state_ini_path;
    bool hp = false, fs = false, nr = false, nw = false, nrag = false, nbe = false;
    int fp = kDefaultFitnessPreset, ft = 0;
    if (load_state_file(state_ini_path, hp, fs, nr, nw, nrag, nbe, fp, ft, g_undo)) {
        g_always_max_health.store(hp, std::memory_order_relaxed);
        g_inf_focus_stamina.store(fs, std::memory_order_relaxed);
        g_no_reload.store(nr, std::memory_order_relaxed);
        g_never_wanted.store(nw, std::memory_order_relaxed);
        g_no_ragdoll.store(nrag, std::memory_order_relaxed);
        g_no_bike_ejection.store(nbe, std::memory_order_relaxed);
        g_fitness_preset.store(fp, std::memory_order_relaxed);
        g_fatness_tier.store(ft, std::memory_order_relaxed);
        Logger::write("player: loaded state (hp=%d fs=%d nr=%d nw=%d nrag=%d nbe=%d fit=%d fat=%d undo=%d/%d)",
                      int(hp), int(fs), int(nr), int(nw), int(nrag), int(nbe), fp, ft, int(g_undo[0].valid), int(g_undo[1].valid));
    }
    refresh_script_tick_need();
}

int get_fitness_preset() { return g_fitness_preset.load(std::memory_order_relaxed); }

void set_fitness_preset(int preset_idx) {
    g_fitness_preset.store(std::clamp(preset_idx, 0, kFitnessPresetCount - 1), std::memory_order_relaxed);
    persist_now();
}

int get_fatness_tier() { return g_fatness_tier.load(std::memory_order_relaxed); }

void set_fatness_tier(int tier_idx) {
    g_fatness_tier.store(std::clamp(tier_idx, 0, kFatnessTierCount - 1), std::memory_order_relaxed);
    persist_now();
}

bool bind(uintptr_t image_base, std::string* err) {
    g_bound = false;
    g_base = image_base;
    if (!image_base) { if (err) *err = "null image base"; return false; }
    for (const auto& sig : kPlayerSigs) {
        uint8_t got[12]{};
        if (!rpm_copy(image_base + sig.rva, got, 12) || std::memcmp(got, sig.bytes, 12) != 0) {
            if (err) *err = std::string("signature mismatch at ") + sig.name;
            Logger::write("player: signature mismatch at %s (0x%08X)", sig.name, sig.rva);
            return false;
        }
    }
    g_bound = true;
    Logger::write("player: bound cleanly (%zu/%zu signatures verified)", std::size(kPlayerSigs), std::size(kPlayerSigs));
    return true;
}

bool verify_pe_file(const std::filesystem::path& exe_path, std::string* report) {
    std::ifstream f(exe_path, std::ios::binary);
    if (!f) { if (report) *report = "cannot open executable"; return false; }
    IMAGE_DOS_HEADER dos{};
    f.read(reinterpret_cast<char*>(&dos), sizeof(dos));
    if (dos.e_magic != IMAGE_DOS_SIGNATURE) return false;
    f.seekg(dos.e_lfanew);
    uint32_t sig_pe = 0;
    IMAGE_FILE_HEADER fh{};
    f.read(reinterpret_cast<char*>(&sig_pe), sizeof(sig_pe));
    f.read(reinterpret_cast<char*>(&fh), sizeof(fh));
    if (sig_pe != IMAGE_NT_SIGNATURE) return false;
    f.seekg(fh.SizeOfOptionalHeader, std::ios::cur);
    std::vector<IMAGE_SECTION_HEADER> secs(fh.NumberOfSections);
    f.read(reinterpret_cast<char*>(secs.data()), static_cast<std::streamsize>(secs.size() * sizeof(IMAGE_SECTION_HEADER)));

    auto rva_to_file = [&](uint32_t rva, uint32_t& out_off) -> bool {
        for (const auto& s : secs) {
            uint32_t span = std::max(s.Misc.VirtualSize, s.SizeOfRawData);
            if (rva >= s.VirtualAddress && rva < s.VirtualAddress + span) {
                out_off = s.PointerToRawData + (rva - s.VirtualAddress);
                return true;
            }
        }
        return false;
    };

    size_t matched = 0;
    for (const auto& s : kPlayerSigs) {
        uint32_t foff = 0;
        if (!rva_to_file(s.rva, foff)) { if (report) *report = std::string("unmapped RVA ") + s.name; return false; }
        uint8_t buf[12]{};
        f.seekg(foff);
        f.read(reinterpret_cast<char*>(buf), 12);
        if (std::memcmp(buf, s.bytes, 12) != 0) { if (report) *report = std::string("mismatch at ") + s.name; return false; }
        ++matched;
    }
    if (report) *report = "player: " + std::to_string(matched) + "/" + std::to_string(std::size(kPlayerSigs)) + " signatures match 1.0.2.1";
    return true;
}

PlayerStatus read_status() {
    PlayerStatus st{};
    st.always_max_health = g_always_max_health.load(std::memory_order_relaxed);
    st.infinite_focus_stamina = g_inf_focus_stamina.load(std::memory_order_relaxed);
    st.inf_ammo_weapon_count = g_inf_ammo_count.load(std::memory_order_relaxed);
    if (!g_bound) return st;

    dispatch::run_sync([&] {
        uintptr_t ped = get_local_ped();
        if (!ped) return;
        st.valid = true;
        uint32_t ch = get_active_char_hash();
        int who = char_hash_to_who(ch);
        st.character = who_name(who);
        st.health = read_ped_health_int(ped);
        st.max_health = read_ped_max_health_int(ped);

        uint8_t en = 0;
        if (seh::run_guarded([&] { en = reinterpret_cast<IsSpecAbilEnabledFn>(g_base + kIsSpecAbilEnabledRva)(ped, 0); }) && en) {
            st.focus_enabled = true;
            float amt = 0.0f;
            if (seh::run_guarded([&] { amt = reinterpret_cast<GetSpecAbilAmountFn>(g_base + kGetSpecAbilAmountRva)(ped, 0); }) && std::isfinite(amt)) {
                st.focus = amt;
            }
        }

        ScriptEntity se = get_player_script_entity();
        uint32_t cur_w = get_current_weapon_hash(se);
        if (cur_w && cur_w != kUnarmedWeapon) {
            st.current_weapon = cur_w;
            bool inf = is_weapon_in_inf_list(cur_w);
            if (!inf) {
                uint8_t eng_inf = 0;
                if (seh::run_guarded([&] { eng_inf = reinterpret_cast<GetPedInfAmmoFn>(g_base + kGetPedInfiniteAmmoInnerRva)(&se, cur_w); })) {
                    inf = (eng_inf != 0);
                }
            }
            st.current_weapon_inf_ammo = inf;
        }

        // Read Armour (vital 1)
        float arm_max = 0.0f;
        if (seh::run_guarded([&] { arm_max = reinterpret_cast<GetPedVitalMaxFn>(g_base + kGetPedVitalMaxRva)(ped, 1); }) && std::isfinite(arm_max) && arm_max > 0.0f) {
            st.max_armour = arm_max;
            st.armour = arm_max;
        }

        // Read Wanted level
        if (se.valid()) {
            nat::NativeArgs wa; wa.push_entity(se);
            st.wanted_level = std::clamp(nat::invoke_i32(g_base, kNatGetWantedLevelRva, wa, 0), 0, 6);
        }

        st.no_reload = g_no_reload.load(std::memory_order_relaxed);
        st.no_ragdoll = g_no_ragdoll.load(std::memory_order_relaxed);
        st.no_bike_ejection = g_no_bike_ejection.load(std::memory_order_relaxed);
        st.never_wanted = g_never_wanted.load(std::memory_order_relaxed);
        st.police_ignore = g_police_ignore.load(std::memory_order_relaxed);
        st.everyone_ignore = g_everyone_ignore.load(std::memory_order_relaxed);
        st.run_speed_idx = g_run_speed_idx.load(std::memory_order_relaxed);
        st.super_jump_idx = g_super_jump_idx.load(std::memory_order_relaxed);

        if (who >= 0) {
            st.has_fitness_undo = g_undo[who].valid;
            int cid = get_character_id(ch);
            if (cid >= 0) {
                int m = get_char_attr(cid, kAttrMuscle);
                int w = get_char_attr(cid, kAttrWeight);
                if (m >= 0 && m <= 100) st.muscle = m;
                if (w >= 0 && w <= 100) st.weight = w;
            }
            st.saved_outfits = static_cast<int>(read_populated_saved_outfits(ch).size());
            st.criminal_profile = read_criminal_profile_idx(who, &st.criminal_score);
        }
        st.relationship = read_relationship_int();
    }, 250);
    return st;
}

PlayerResult refresh_health() {
    if (!g_bound) return {false, "Player module not bound"};
    PlayerResult res{false, "Game world not active — unpause first"};
    dispatch::run_sync([&] {
        uintptr_t ped = get_local_ped();
        if (!ped) { res = {false, "No active player character"}; return; }
        fill_ped_health_and_vitals(ped, true);
        int hp = read_ped_health_int(ped);
        int mx = read_ped_max_health_int(ped);
        char buf[96];
        if (hp >= 0 && mx > 0) std::snprintf(buf, sizeof(buf), "Health & vitals maxed (%d / %d)", hp, mx);
        else std::snprintf(buf, sizeof(buf), "Health, vitals & stamina restored");
        Logger::write("player: refresh_health -> %s", buf);
        res = {true, buf};
    });
    return res;
}

PlayerResult refresh_focus() {
    if (!g_bound) return {false, "Player module not bound"};
    PlayerResult res{false, "Game world not active — unpause first"};
    dispatch::run_sync([&] {
        uintptr_t ped = get_local_ped();
        if (!ped) { res = {false, "No active player character"}; return; }
        uint8_t en = 0;
        if (!seh::run_guarded([&] { en = reinterpret_cast<IsSpecAbilEnabledFn>(g_base + kIsSpecAbilEnabledRva)(ped, 0); }) || !en) {
            res = {false, "Focus ability isn't unlocked yet"};
            return;
        }
        float before = 0.0f, after = 0.0f;
        auto get_amt = reinterpret_cast<GetSpecAbilAmountFn>(g_base + kGetSpecAbilAmountRva);
        seh::run_guarded([&] { before = get_amt(ped, 0); });
        top_up_focus_on_script(ped);
        seh::run_guarded([&] { after = get_amt(ped, 0); });
        char buf[96];
        if (after - before <= 0.01f && after > 0.0f) std::snprintf(buf, sizeof(buf), "Focus already at max (%.0f)", double(after));
        else std::snprintf(buf, sizeof(buf), "Focus refilled to max (%.0f)", double(after));
        Logger::write("player: refresh_focus %.1f -> %.1f", double(before), double(after));
        res = {true, buf};
    });
    return res;
}

bool is_always_max_health() { return g_always_max_health.load(std::memory_order_relaxed); }

PlayerResult set_always_max_health(bool enabled) {
    if (!g_bound) {
        g_always_max_health.store(false, std::memory_order_relaxed);
        refresh_script_tick_need();
        return {false, "Player module not bound"};
    }
    g_always_max_health.store(enabled, std::memory_order_relaxed);
    refresh_script_tick_need();
    persist_now();

    dispatch::run_sync([&] {
        uintptr_t ped = get_local_ped();
        if (!ped) return;
        apply_invincible_flags(ped, enabled);
        if (enabled) fill_ped_health_and_vitals(ped, false);
    }, 250);

    Logger::write("player: always_max_health = %s (persisted)", enabled ? "ON" : "OFF");
    return {true, enabled ? "Always Max Health ON (Saved across restarts)" : "Always Max Health OFF"};
}

bool is_infinite_focus_stamina() { return g_inf_focus_stamina.load(std::memory_order_relaxed); }

PlayerResult set_infinite_focus_stamina(bool enabled) {
    if (!g_bound) {
        g_inf_focus_stamina.store(false, std::memory_order_relaxed);
        refresh_script_tick_need();
        return {false, "Player module not bound"};
    }
    g_inf_focus_stamina.store(enabled, std::memory_order_relaxed);
    refresh_script_tick_need();
    persist_now();

    if (enabled) {
        dispatch::run_sync([&] {
            uintptr_t ped = get_local_ped();
            if (!ped) return;
            seh::run_guarded([&] { reinterpret_cast<RestorePedStaminaFn>(g_base + kRestorePedStaminaRva)(ped, 100.0f); });
            top_up_focus_on_script(ped);
        }, 250);
    }

    Logger::write("player: infinite_focus_stamina = %s (persisted)", enabled ? "ON" : "OFF");
    return {true, enabled ? "Infinite Focus & Stamina ON (Saved)" : "Infinite Focus & Stamina OFF"};
}

PlayerResult toggle_current_weapon_infinite_ammo() {
    if (!g_bound) return {false, "Player module not bound"};
    PlayerResult res{false, "Game world not active — unpause first"};
    dispatch::run_sync([&] {
        uintptr_t ped = get_local_ped();
        if (!ped) { res = {false, "No active player character"}; return; }
        ScriptEntity se = get_player_script_entity();
        uint32_t w = get_current_weapon_hash(se);
        if (!w || w == kUnarmedWeapon) {
            res = {false, "Hold a weapon in your hands first"};
            return;
        }
        auto it = std::find(g_inf_ammo_weapons.begin(), g_inf_ammo_weapons.end(), w);
        bool enable = (it == g_inf_ammo_weapons.end());
        if (enable) {
            g_inf_ammo_weapons.push_back(w);
            seh::run_guarded([&] {
                reinterpret_cast<SetPedInfAmmoFn>(g_base + kSetPedInfiniteAmmoInnerRva)(&se, 1u, w);
            });
            top_up_weapon_ammo(ped, se, w);
        } else {
            g_inf_ammo_weapons.erase(it);
            seh::run_guarded([&] {
                reinterpret_cast<SetPedInfAmmoFn>(g_base + kSetPedInfiniteAmmoInnerRva)(&se, 0u, w);
            });
        }
        g_inf_ammo_count.store(static_cast<int>(g_inf_ammo_weapons.size()), std::memory_order_release);
        refresh_script_tick_need();

        char buf[112];
        std::snprintf(buf, sizeof(buf), "Infinite Ammo %s for held weapon (0x%08X)", enable ? "ON" : "OFF", w);
        Logger::write("player: %s (active weapons=%zu)", buf, g_inf_ammo_weapons.size());
        res = {true, buf};
    }, 300);
    return res;
}

int get_inf_ammo_weapon_count() {
    return g_inf_ammo_count.load(std::memory_order_relaxed);
}

PlayerResult clear_all_infinite_ammo() {
    if (!g_bound) return {false, "Player module not bound"};
    int cleared = 0;
    dispatch::run_sync([&] {
        ScriptEntity se = get_player_script_entity();
        for (uint32_t w : g_inf_ammo_weapons) {
            if (se.valid()) {
                seh::run_guarded([&] {
                    reinterpret_cast<SetPedInfAmmoFn>(g_base + kSetPedInfiniteAmmoInnerRva)(&se, 0u, w);
                });
            }
            ++cleared;
        }
        g_inf_ammo_weapons.clear();
        g_inf_ammo_count.store(0, std::memory_order_release);
        refresh_script_tick_need();
    }, 300);
    if (cleared == 0 && g_inf_ammo_count.load(std::memory_order_relaxed) > 0) {
        g_inf_ammo_weapons.clear();
        g_inf_ammo_count.store(0, std::memory_order_release);
        refresh_script_tick_need();
    }
    return {true, "Infinite Ammo disabled for all weapons"};
}

bool has_any_fitness_undo() {
    return g_undo[0].valid || g_undo[1].valid;
}

PlayerResult apply_criminal_profile(int profile_idx) {
    if (!g_bound) return {false, "Player module not bound"};
    profile_idx = std::clamp(profile_idx, 0, kCriminalProfileCount - 1);
    PlayerResult res{false, "Game world not active — unpause first"};
    dispatch::run_sync([&] {
        uintptr_t ped = get_local_ped();
        if (!ped) { res = {false, "No active player character"}; return; }
        uint32_t ch = get_active_char_hash();
        int who = char_hash_to_who(ch);
        if (who < 0) { res = {false, "Play as Jason or Lucia to adjust Criminal Profile"}; return; }

        const uint32_t key = crim_key_for_who(who);
        static constexpr float kScores[4] = {0.0f, -26.0f, -56.0f, -85.0f};
        bool ok = seh::run_guarded([&] {
            if (profile_idx == 4) {
                reinterpret_cast<CrimSetIntFn>(g_base + kCrimSetConditionInnerRva)(key, 3);
            } else {
                int cur_cond = reinterpret_cast<CrimGetIntFn>(g_base + kCrimGetConditionInnerRva)(key);
                if (cur_cond != 0) {
                    reinterpret_cast<CrimSetIntFn>(g_base + kCrimSetConditionInnerRva)(key, 0);
                }
                reinterpret_cast<CrimSetScoreFn>(g_base + kCrimSetScoreInnerRva)(key, kScores[profile_idx]);
            }
        });
        if (!ok) { res = {false, "Engine fault while setting Criminal Profile"}; return; }

        float after_sc = 0.0f;
        int after_idx = read_criminal_profile_idx(who, &after_sc);
        std::string msg = std::string(who_name(who)) + ": Criminal Profile -> " +
                          criminal_profile_label(after_idx >= 0 ? after_idx : profile_idx);
        Logger::write("player: criminal_profile(%s -> %d) reads idx=%d score=%.1f",
                      who_name(who), profile_idx, after_idx, double(after_sc));
        res = {true, msg};
    }, 300);
    return res;
}

PlayerResult apply_relationship(int points) {
    if (!g_bound) return {false, "Player module not bound"};
    points = std::clamp(points, 0, 100);
    PlayerResult res{false, "Game world not active — unpause first"};
    dispatch::run_sync([&] {
        if (!get_local_ped()) { res = {false, "No active player character"}; return; }
        uintptr_t obj = get_rel_object();
        if (!obj) { res = {false, "Relationship state unavailable right now"}; return; }
        if (!submit_rel_points(obj, points)) {
            res = {false, "Failed to update relationship points"};
            return;
        }
        // Schedule non-blocking grade update 250 ms later on script tick (zero Sleep!)
        g_rel_pending = {true, points, obj, GetTickCount64() + 250};
        g_rel_pending_flag.store(true, std::memory_order_release);
        refresh_script_tick_need();

        char buf[96];
        std::snprintf(buf, sizeof(buf), "Jason & Lucia Relationship -> %d%% (%s)", points, relationship_tier_label(points));
        Logger::write("player: relationship set %d (grade %d scheduled)", points, relationship_grade_for_points(points));
        res = {true, buf};
    }, 300);
    return res;
}

// ---- Additional Player Stats & Toggles (All Verified on GTA VI 1.0.2.1) ----

bool needs_script_tick() {
    return g_always_max_health.load(std::memory_order_relaxed) ||
           g_inf_focus_stamina.load(std::memory_order_relaxed) ||
           g_no_reload.load(std::memory_order_relaxed) ||
           g_no_ragdoll.load(std::memory_order_relaxed) ||
           g_no_bike_ejection.load(std::memory_order_relaxed) ||
           g_never_wanted.load(std::memory_order_relaxed) ||
           g_police_ignore.load(std::memory_order_relaxed) ||
           g_everyone_ignore.load(std::memory_order_relaxed) ||
           (g_run_speed_idx.load(std::memory_order_relaxed) > 0) ||
           (g_super_jump_idx.load(std::memory_order_relaxed) > 0) ||
           g_switch_watching.load(std::memory_order_relaxed) ||
           g_rel_pending_flag.load(std::memory_order_relaxed) ||
           g_clear_wanted_active.load(std::memory_order_relaxed) ||
           g_swap_pending_flag.load(std::memory_order_relaxed) ||
           g_pending_look_flag.load(std::memory_order_relaxed) ||
           (g_inf_ammo_count.load(std::memory_order_relaxed) > 0);
}

bool needs_fast_tick() {
    return g_no_ragdoll.load(std::memory_order_relaxed) ||
           g_everyone_ignore.load(std::memory_order_relaxed) ||
           (g_run_speed_idx.load(std::memory_order_relaxed) > 0) ||
           (g_super_jump_idx.load(std::memory_order_relaxed) > 0) ||
           g_switch_watching.load(std::memory_order_relaxed) ||
           g_clear_wanted_active.load(std::memory_order_relaxed);
}

PlayerResult refill_armour() {
    if (!g_bound) return {false, "Player module not bound"};
    PlayerResult res{false, "Game world not active — unpause first"};
    dispatch::run_sync([&] {
        uintptr_t ped = get_local_ped();
        if (!ped) { res = {false, "No active player character"}; return; }
        ScriptEntity se = get_player_script_entity();
        if (se.valid()) {
            nat::NativeArgs a;
            a.push_entity(se);
            a.push_i32(static_cast<int32_t>(nat::joaat_lower("standard_player_armour")));
            nat::invoke_void(g_base, kNatArmourProfileRva, a);
        }
        auto get_vmax = reinterpret_cast<GetPedVitalMaxFn>(g_base + kGetPedVitalMaxRva);
        auto set_v    = reinterpret_cast<SetPedVitalFn>(g_base + kSetPedVitalRva);
        float vmax = 0.0f;
        seh::run_guarded([&] { vmax = get_vmax(ped, 1); });
        if (std::isfinite(vmax) && vmax > 0.0f) {
            seh::run_guarded([&] { set_v(ped, vmax, 1); });
            char buf[96];
            std::snprintf(buf, sizeof(buf), "Armour refilled (%.0f / %.0f)", double(vmax), double(vmax));
            Logger::write("player: refill_armour -> %s", buf);
            res = {true, buf};
        } else {
            res = {true, "Armour profile applied (equip a vest to unlock bar)"};
        }
    }, 300);
    return res;
}

PlayerResult fill_consumables() {
    if (!g_bound) return {false, "Player module not bound"};
    PlayerResult res{false, "Game world not active — unpause first"};
    dispatch::run_sync([&] {
        if (!get_local_ped()) { res = {false, "No active player character"}; return; }
        static constexpr uint32_t kItems[5] = {
            0x2D06662Eu, // Zombix
            0x11B52F05u, // Adrenaline
            0x3C9C3511u, // Cigarettes
            0x2C9435B6u, // Cigars
            0xDBECA8C0u, // Vapes
        };
        static constexpr int kQtys[5] = {5, 3, 20, 3, 3};
        int added = 0;
        if (wallet::add_items(kItems, kQtys, 5, &added)) {
            char buf[96];
            std::snprintf(buf, sizeof(buf), "Consumables topped up (+%d items)", added);
            res = {true, buf};
        } else {
            res = {false, "Consumables full or inventory not ready"};
        }
    }, 500);
    return res;
}

PlayerResult clean_up_ped() {
    if (!g_bound) return {false, "Player module not bound"};
    PlayerResult res{false, "Game world not active — unpause first"};
    dispatch::run_sync([&] {
        uintptr_t ped = get_local_ped();
        if (!ped) { res = {false, "No active player character"}; return; }
        seh::run_guarded([&] {
            reinterpret_cast<ClearPedSimpleFn>(g_base + kClearPedBloodRva)(ped);
            reinterpret_cast<ClearPedSimpleFn>(g_base + kClearPedWetnessRva)(ped);
        });
        res = {true, "Cleaned blood & wetness off character"};
    }, 250);
    return res;
}

bool is_no_reload() { return g_no_reload.load(std::memory_order_relaxed); }
PlayerResult set_no_reload(bool enabled) {
    if (!g_bound) return {false, "Player module not bound"};
    g_no_reload.store(enabled, std::memory_order_relaxed);
    refresh_script_tick_need();
    persist_now();
    dispatch::run_sync([&] {
        ScriptEntity se = get_player_script_entity();
        if (!se.valid()) return;
        nat::NativeArgs a; a.push_entity(se); a.push_bool(enabled);
        nat::invoke_void(g_base, kNatSetInfAmmoClipRva, a);
    }, 250);
    return {true, enabled ? "No Reload (Bottomless Clip) ON" : "No Reload OFF"};
}

static void apply_ragdoll_state(const ScriptEntity& se, bool no_rag) {
    if (!se.valid()) return;
    nat::NativeArgs a1; a1.push_entity(se); a1.push_bool(!no_rag);
    nat::invoke_void(g_base, kNatSetCanRagdollRva, a1);
    nat::invoke_void(g_base, kNatSetCanRagdollImpactRva, a1);
    nat::NativeArgs a2; a2.push_entity(se);
    if (no_rag) {
        a2.push_i32(kRagdollBlockAll);
        nat::invoke_void(g_base, kNatSetRagdollBlockRva, a2);
    } else {
        a2.push_u32(static_cast<uint32_t>(kRagdollBlockAll));
        nat::invoke_void(g_base, kNatClearRagdollBlockRva, a2);
    }
}

bool is_no_ragdoll() { return g_no_ragdoll.load(std::memory_order_relaxed); }
PlayerResult set_no_ragdoll(bool enabled) {
    if (!g_bound) return {false, "Player module not bound"};
    g_no_ragdoll.store(enabled, std::memory_order_relaxed);
    refresh_script_tick_need();
    persist_now();
    dispatch::run_sync([&] {
        apply_ragdoll_state(get_player_script_entity(), enabled);
    }, 250);
    return {true, enabled ? "No Ragdoll ON" : "No Ragdoll OFF"};
}

bool is_no_bike_ejection() { return g_no_bike_ejection.load(std::memory_order_relaxed); }
PlayerResult set_no_bike_ejection(bool enabled) {
    if (!g_bound) return {false, "Player module not bound"};
    g_no_bike_ejection.store(enabled, std::memory_order_relaxed);
    refresh_script_tick_need();
    persist_now();
    dispatch::run_sync([&] {
        ScriptEntity se = get_player_script_entity();
        if (!se.valid()) return;
        nat::NativeArgs a; a.push_entity(se); a.push_i32(enabled ? 1 : 0);
        nat::invoke_void(g_base, kNatSetKnockedOffVehRva, a);
    }, 250);
    return {true, enabled ? "No Bike Ejection ON" : "No Bike Ejection OFF"};
}

bool is_never_wanted() { return g_never_wanted.load(std::memory_order_relaxed); }
PlayerResult set_never_wanted(bool enabled) {
    if (!g_bound) return {false, "Player module not bound"};
    g_never_wanted.store(enabled, std::memory_order_relaxed);
    if (enabled) g_six_star_cap = false;
    refresh_script_tick_need();
    persist_now();
    dispatch::run_sync([&] {
        ScriptEntity se = get_player_script_entity();
        if (enabled) {
            nat::NativeArgs c; c.push_i32(0);
            nat::invoke_void(g_base, kNatSetMaxWantedRva, c);
            if (se.valid()) {
                nat::NativeArgs d; d.push_entity(se); d.push_bool(true);
                nat::invoke_void(g_base, kNatDisableWantedRva, d);
                nat::NativeArgs clr; clr.push_entity(se);
                nat::invoke_void(g_base, kNatClearWantedLevelRva, clr);
            }
        } else {
            if (se.valid()) {
                nat::NativeArgs d; d.push_entity(se); d.push_bool(false);
                nat::invoke_void(g_base, kNatDisableWantedRva, d);
            }
            nat::NativeArgs c; c.push_i32(5);
            nat::invoke_void(g_base, kNatSetMaxWantedRva, c);
        }
    }, 250);
    return {true, enabled ? "Never Wanted ON (Saved)" : "Never Wanted OFF"};
}

PlayerResult clear_wanted_level() {
    if (!g_bound) return {false, "Player module not bound"};
    PlayerResult res{false, "Game world not active — unpause first"};
    dispatch::run_sync([&] {
        ScriptEntity se = get_player_script_entity();
        if (!se.valid()) { res = {false, "No active player character"}; return; }
        g_six_star_cap = false;
        g_clear_wanted_prev_cap = std::clamp(nat::invoke_i32(g_base, kNatGetMaxWantedRva, {}, 5), 1, 5);
        nat::NativeArgs cap0; cap0.push_i32(0);
        nat::invoke_void(g_base, kNatSetMaxWantedRva, cap0);
        nat::NativeArgs dis; dis.push_entity(se); dis.push_bool(true);
        nat::invoke_void(g_base, kNatDisableWantedRva, dis);
        nat::NativeArgs clr; clr.push_entity(se);
        nat::invoke_void(g_base, kNatClearWantedLevelRva, clr);
        g_clear_wanted_until_ms = GetTickCount64() + 1000;
        g_clear_wanted_active.store(true, std::memory_order_release);
        refresh_script_tick_need();
        res = {true, "Wanted level cleared (holding 0 stars 1s)"};
    }, 300);
    return res;
}

PlayerResult set_wanted_level(int stars) {
    if (!g_bound) return {false, "Player module not bound"};
    if (g_never_wanted.load(std::memory_order_relaxed)) {
        return {false, "Turn off Never Wanted first"};
    }
    stars = std::clamp(stars, 0, 6);
    PlayerResult res{false, "Game world not active — unpause first"};
    dispatch::run_sync([&] {
        ScriptEntity se = get_player_script_entity();
        if (!se.valid()) { res = {false, "No active player character"}; return; }
        nat::NativeArgs dis; dis.push_entity(se); dis.push_bool(false);
        nat::invoke_void(g_base, kNatDisableWantedRva, dis);
        nat::NativeArgs clr; clr.push_entity(se);
        nat::invoke_void(g_base, kNatClearWantedLevelRva, clr);
        if (stars == 6) {
            nat::NativeArgs c6; c6.push_i32(6);
            nat::invoke_void(g_base, kNatSetMaxWantedRva, c6);
            nat::NativeArgs sc; sc.push_i32(kSixStarScoreCap);
            nat::invoke_void(g_base, kNatSetMaxWanted2Rva, sc);
            g_six_star_cap = true;
        } else {
            nat::NativeArgs c5; c5.push_i32(5);
            nat::invoke_void(g_base, kNatSetMaxWantedRva, c5);
            g_six_star_cap = false;
        }
        if (stars > 0) {
            nat::NativeArgs r; r.push_entity(se); r.push_i32(stars);
            nat::invoke_void(g_base, kNatRaiseWantedRva, r);
        }
        char buf[64];
        std::snprintf(buf, sizeof(buf), "Wanted level set to %d %s", stars, stars == 1 ? "star" : "stars");
        res = {true, buf};
    }, 300);
    return res;
}

bool is_police_ignore() { return g_police_ignore.load(std::memory_order_relaxed); }
PlayerResult set_police_ignore(bool enabled) {
    if (!g_bound) return {false, "Player module not bound"};
    g_police_ignore.store(enabled, std::memory_order_relaxed);
    refresh_script_tick_need();
    dispatch::run_sync([&] {
        ScriptEntity se = get_player_script_entity();
        if (!se.valid()) return;
        nat::NativeArgs a; a.push_entity(se); a.push_bool(enabled);
        nat::invoke_void(g_base, kNatPoliceIgnoreRva, a);
    }, 250);
    return {true, enabled ? "Police Ignore You ON" : "Police Ignore You OFF"};
}

bool is_everyone_ignore() { return g_everyone_ignore.load(std::memory_order_relaxed); }
PlayerResult set_everyone_ignore(bool enabled) {
    if (!g_bound) return {false, "Player module not bound"};
    g_everyone_ignore.store(enabled, std::memory_order_relaxed);
    refresh_script_tick_need();
    dispatch::run_sync([&] {
        ScriptEntity se = get_player_script_entity();
        if (!se.valid()) return;
        nat::NativeArgs a; a.push_entity(se); a.push_bool(enabled);
        nat::invoke_void(g_base, kNatEveryoneIgnoreRva, a);
    }, 250);
    return {true, enabled ? "Everyone Ignores You ON" : "Everyone Ignores You OFF"};
}

int get_run_speed_idx() { return g_run_speed_idx.load(std::memory_order_relaxed); }
PlayerResult set_run_speed_idx(int idx) {
    idx = std::clamp(idx, 0, kRunSpeedPresetCount - 1);
    g_run_speed_idx.store(idx, std::memory_order_relaxed);
    g_run_boost = {};
    refresh_script_tick_need();
    if (idx == 0 && g_bound) {
        dispatch::run_sync([&] {
            ScriptEntity se = get_player_script_entity();
            if (!se.valid()) return;
            nat::NativeArgs a; a.push_entity(se); a.push_f32(1.0f);
            nat::invoke_void(g_base, kNatSetMoveRateRva, a);
        }, 250);
    }
    return {true, std::string("Run Speed: ") + run_speed_preset_label(idx)};
}

int get_super_jump_idx() { return g_super_jump_idx.load(std::memory_order_relaxed); }
PlayerResult set_super_jump_idx(int idx) {
    idx = std::clamp(idx, 0, kSuperJumpPresetCount - 1);
    g_super_jump_idx.store(idx, std::memory_order_relaxed);
    g_jump = {};
    refresh_script_tick_need();
    return {true, std::string("Super Jump: ") + super_jump_preset_label(idx)};
}

PlayerResult apply_fatness_tier(int tier_idx) {
    if (!g_bound) return {false, "Player module not bound"};
    tier_idx = std::clamp(tier_idx, 0, kFatnessTierCount - 1);
    set_fatness_tier(tier_idx);

    uint32_t ch = 0;
    int who = -1;
    if (!dispatch::run_sync([&] {
        if (!get_local_ped()) return;
        ch = get_active_char_hash();
        who = char_hash_to_who(ch);
    }, 300)) return {false, "Game world not active — unpause first"};
    if (who < 0) return {false, "Play as Jason or Lucia to change fatness"};

    LocatedPhysique loc = locate_physique_once(who);
    const int w_rank = fatness_weight_rank(tier_idx);

    PlayerResult res{false, "Game world not active"};
    dispatch::run_sync([&] {
        uintptr_t ped = get_local_ped();
        if (!ped) { res = {false, "No active player character"}; return; }
        const int cid = get_character_id(ch);

        // Save Undo snapshot before editing
        FitnessSnapshot snap{};
        if (loc.found && !loc.ambiguous) {
            snap.valid = true;
            snap.body = loc.rec.body; snap.weight = loc.rec.weight;
            snap.str_level = loc.rec.strength.level; snap.str_points = loc.rec.strength.points; snap.str_sessions = loc.rec.strength.sessions;
            snap.crd_level = loc.rec.cardio.level; snap.crd_points = loc.rec.cardio.points; snap.crd_sessions = loc.rec.cardio.sessions;
            snap.foc_level = loc.rec.focus_level; snap.foc_points = loc.rec.focus_points;
        }
        if (cid >= 0) {
            snap.valid = true;
            snap.muscle_rank = get_char_attr(cid, kAttrMuscle);
            snap.weight_rank = get_char_attr(cid, kAttrWeight);
            snap.max_health_rank = get_char_attr(cid, kAttrMaxHealth);
            snap.max_stamina_rank = get_char_attr(cid, kAttrMaxStamina);
        }
        if (snap.valid) { g_undo[who] = snap; persist_now(); }

        bool vm_ok = false;
        bool bw_written = false;
        int32_t old_body = -1, new_body = -1, new_str = -1;
        RedressStatus redress = RedressStatus::Failed;

        if (loc.found && !loc.ambiguous) {
            const uintptr_t fbase = loc.physique_addr + sizeof(uintptr_t);
            const PhysiqueRecord old_rec = loc.rec;
            old_body = old_rec.body;

            // Choose target strength so Overweight & Max Fat actually show a fat body mesh
            // instead of staying a bodybuilder (body 15) or Lucia's weight-ignoring special body 16!
            new_str = old_rec.strength.level;
            if (tier_idx == 3) {
                new_str = 0;                                // Max Fat -> true obese mesh (body 3, Muscle 40, Wt 100)
            } else if (tier_idx == 2) {
                new_str = std::min(new_str, 1);             // Overweight -> visibly heavy/chubby (body 2 or 6)
            } else if (tier_idx == 1 && who == 1 && new_str >= 4) {
                new_str = 3;                                // Lucia str 4 is locked to body 16 regardless of weight
            }

            new_body = (who == 1 && new_str == 4) ? 16 : (4 * new_str + tier_idx);
            const int32_t old_bw[2] = {old_rec.body, old_rec.weight};
            const int32_t new_bw[2] = {new_body, tier_idx};
            if (old_bw[0] != new_bw[0] || old_bw[1] != new_bw[1]) {
                bw_written = wpm_replace(fbase + offsetof(PhysiqueRecord, body), old_bw, new_bw, sizeof(new_bw));
            } else {
                bw_written = true;
            }

            if (new_str != old_rec.strength.level) {
                const SkillVal want_str{new_str, 0, 0};
                wpm_replace(fbase + offsetof(PhysiqueRecord, strength), &old_rec.strength, &want_str, sizeof(want_str));
                sync_training_stat(who, 0xBA36579Au, new_str);
            }

            const int32_t zero_wp = 0; const float zero_wc = 0.0f;
            if (old_rec.weight_points != 0) wpm_replace(fbase + offsetof(PhysiqueRecord, weight_points), &old_rec.weight_points, &zero_wp, sizeof(zero_wp));
            if (old_rec.weight_change != 0.0f) wpm_replace(fbase + offsetof(PhysiqueRecord, weight_change), &old_rec.weight_change, &zero_wc, sizeof(zero_wc));
            vm_ok = bw_written;
            redress = queue_physique_redress(loc);
        }

        if (cid >= 0) {
            set_char_and_ped_attr(cid, ped, kAttrWeight, w_rank);
            if (new_str >= 0) {
                static constexpr int kMuscleLook[5] = {40, 60, 80, 90, 100};
                int m_rank = (who == 0 && new_str >= kTopRegular) ? 100 : kMuscleLook[std::clamp(new_str, 0, 4)];
                set_char_and_ped_attr(cid, ped, kAttrMuscle, m_rank);
            } else if (tier_idx == 3) {
                set_char_and_ped_attr(cid, ped, kAttrMuscle, 40);
            }
        }

        std::string skip_why;
        bool switched = (redress == RedressStatus::Queued) && start_guarded_body_switch(ped, skip_why);
        std::string msg = std::string(who_name(who)) + ": Fatness -> " + fatness_tier_label(tier_idx) +
                          " (Wt " + std::to_string(w_rank) + ")" +
                          (switched ? " (refreshing body...)" : (vm_ok ? " (saved — sleep/reload)" : ""));
        Logger::write("player: apply_fatness_tier(%d) body %d->%d str=%d wpm=%d redress=%d switched=%d -> %s",
                      tier_idx, old_body, new_body, new_str, bw_written ? 1 : 0, int(redress), switched ? 1 : 0, msg.c_str());
        res = {true, msg};
    }, 400);
    return res;
}

PlayerResult apply_training_stat(int skill_idx, int level) {
    if (!g_bound) return {false, "Player module not bound"};
    skill_idx = std::clamp(skill_idx, 0, 2);

    uint32_t ch = 0;
    int who = -1;
    if (!dispatch::run_sync([&] {
        if (!get_local_ped()) return;
        ch = get_active_char_hash();
        who = char_hash_to_who(ch);
    }, 300)) return {false, "Game world not active — unpause first"};
    if (who < 0) return {false, "Play as Jason or Lucia to adjust training"};

    const int max_lvl = (skill_idx == 0 && who == 1) ? 4 : 3;
    level = std::clamp(level, 0, max_lvl);
    LocatedPhysique loc = locate_physique_once(who);

    PlayerResult res{false, "Game world not active"};
    dispatch::run_sync([&] {
        uintptr_t ped = get_local_ped();
        if (!ped) { res = {false, "No active player character"}; return; }
        const int cid = get_character_id(ch);

        RedressStatus redress = RedressStatus::Failed;
        if (loc.found && !loc.ambiguous) {
            const uintptr_t fbase = loc.physique_addr + sizeof(uintptr_t);
            const PhysiqueRecord old_rec = loc.rec;
            if (skill_idx == 0) {
                const SkillVal want{level, 0, 0};
                wpm_replace(fbase + offsetof(PhysiqueRecord, strength), &old_rec.strength, &want, sizeof(want));
                const int32_t new_body = (who == 1 && level == 4) ? 16 : (4 * level + old_rec.weight);
                wpm_replace(fbase + offsetof(PhysiqueRecord, body), &old_rec.body, &new_body, sizeof(new_body));
                sync_training_stat(who, 0xBA36579Au, level);
                if (cid >= 0) {
                    int m_rank = std::clamp(40 + level * 20, 40, 100);
                    set_char_and_ped_attr(cid, ped, kAttrMuscle, m_rank);
                    int steps = std::min(level, kTopRegular) - std::min(old_rec.strength.level, kTopRegular);
                    if (steps != 0) {
                        int old_mh = get_char_attr(cid, kAttrMaxHealth);
                        if (old_mh >= 1 && old_mh <= kAttrMaxSane)
                            set_char_and_ped_attr(cid, ped, kAttrMaxHealth, std::clamp(old_mh + steps * kRewardPerLevel, 1, kAttrMaxSane));
                    }
                }
                redress = queue_physique_redress(loc);
            } else if (skill_idx == 1) {
                const SkillVal want{level, 0, 0};
                wpm_replace(fbase + offsetof(PhysiqueRecord, cardio), &old_rec.cardio, &want, sizeof(want));
                sync_training_stat(who, 0x151FA137u, level);
                if (cid >= 0) {
                    int steps = std::min(level, kTopRegular) - std::min(old_rec.cardio.level, kTopRegular);
                    if (steps != 0) {
                        int old_ms = get_char_attr(cid, kAttrMaxStamina);
                        if (old_ms >= 1 && old_ms <= kAttrMaxSane)
                            set_char_and_ped_attr(cid, ped, kAttrMaxStamina, std::clamp(old_ms + steps * kRewardPerLevel, 1, kAttrMaxSane));
                    }
                }
            } else {
                const int32_t old_f[2] = {old_rec.focus_level, old_rec.focus_points};
                const int32_t want_f[2] = {level, 0};
                wpm_replace(fbase + offsetof(PhysiqueRecord, focus_level), old_f, want_f, sizeof(want_f));
                sync_training_stat(who, 0xE391E9E5u, level);
                top_up_focus_on_script(ped);
            }
        }
        std::string skip_why;
        bool switched = (redress == RedressStatus::Queued) && start_guarded_body_switch(ped, skip_why);
        const char* snames[3] = {"Strength", "Cardio", "Focus"};
        std::string msg = std::string(who_name(who)) + ": " + snames[skill_idx] + " Level -> " +
                          std::to_string(level + 1) + (switched ? " (refreshing body...)" : "");
        res = {true, msg};
    }, 400);
    return res;
}

PlayerResult apply_max_capacity(int tier_idx) {
    if (!g_bound) return {false, "Player module not bound"};
    tier_idx = std::clamp(tier_idx, 0, kMaxCapPresetCount - 1);
    const int val = max_cap_preset_value(tier_idx);
    PlayerResult res{false, "Game world not active — unpause first"};
    dispatch::run_sync([&] {
        uintptr_t ped = get_local_ped();
        if (!ped) { res = {false, "No active player character"}; return; }
        uint32_t ch = get_active_char_hash();
        int cid = get_character_id(ch);
        if (cid < 0) { res = {false, "Character attributes unavailable"}; return; }
        set_char_and_ped_attr(cid, ped, kAttrMaxHealth, val);
        set_char_and_ped_attr(cid, ped, kAttrMaxStamina, val);
        fill_ped_health_and_vitals(ped, false);
        char buf[96];
        std::snprintf(buf, sizeof(buf), "Max Health & Stamina Capacity -> %d", val);
        res = {true, buf};
    }, 300);
    return res;
}

PlayerResult bring_other_protagonist() {
    if (!g_bound) return {false, "Player module not bound"};
    PlayerResult res{false, "Game world not active — unpause first"};
    dispatch::run_sync([&] {
        ScriptEntity me = get_player_script_entity();
        ScriptEntity other = nat::invoke_entity(g_base, kNatGetSecondaryPedRva);
        if (!me.valid() || !other.valid()) { res = {false, "Other protagonist not available right now"}; return; }
        nat::NativeArgs ex; ex.push_entity(other);
        if (!nat::invoke_bool(g_base, kNatDoesEntityExistRva, ex)) { res = {false, "Other protagonist isn't spawned"}; return; }

        nat::NativeArgs ca; ca.push_entity(me); ca.push_bool(true);
        NatVec3 pos = nat::invoke_vec3(g_base, kNatGetEntityCoordsRva, ca);
        nat::NativeArgs fa; fa.push_entity(me);
        NatVec3 fwd = nat::invoke_vec3(g_base, kNatGetForwardVecRva, fa);
        NatVec3 dst{pos.x + fwd.x * 2.5f, pos.y + fwd.y * 2.5f, pos.z, 0.0f};

        nat::NativeArgs tp; tp.push_entity(other); tp.push_vec3(dst);
        tp.push_bool(true); tp.push_bool(true); tp.push_bool(false); tp.push_f32(-1.0f);
        nat::invoke_void(g_base, kNatSetEntityCoordsNoOffRva, tp);
        res = {true, "Brought other protagonist in front of you"};
    }, 300);
    return res;
}

PlayerResult swap_character() {
    if (!g_bound) return {false, "Player module not bound"};
    PlayerResult res{false, "Game world not active — unpause first"};
    dispatch::run_sync([&] {
        uintptr_t ped = get_local_ped();
        if (!ped) { res = {false, "No active player character"}; return; }
        if (is_screen_fading_or_out() || is_ped_dead_or_dying(ped) || is_player_in_vehicle() || is_mission_flag_on()) {
            res = {false, "Swap works on foot outside fades/missions/vehicles"};
            return;
        }
        uint32_t ch = get_active_char_hash();
        int who = char_hash_to_who(ch);
        if (who < 0) { res = {false, "Play as Jason or Lucia to swap"}; return; }
        uint32_t target_hash = (who == 0) ? kLuciaHash : kJasonHash;
        const char* target_name = (who == 0) ? "Lucia" : "Jason";

        nat::NativeArgs pc; pc.push_u32(target_hash);
        ScriptEntity pers = nat::invoke_entity(g_base, kNatGetPersCharRva, pc);
        ScriptEntity target{};
        if (pers.valid()) {
            nat::NativeArgs pp; pp.push_entity(pers);
            target = nat::invoke_entity(g_base, kNatGetPersCharPedRva, pp);
        }
        if (!target.valid()) {
            target = nat::invoke_entity(g_base, kNatGetSecondaryPedRva);
        }
        if (!target.valid()) {
            res = {false, std::string(target_name) + " is not available right now"};
            return;
        }
        nat::NativeArgs ex; ex.push_entity(target);
        if (!nat::invoke_bool(g_base, kNatDoesEntityExistRva, ex) || nat::invoke_bool(g_base, kNatIsEntityDeadRva, ex)) {
            res = {false, std::string(target_name) + " isn't spawned or is down"};
            return;
        }

        ScriptEntity me = get_player_script_entity();
        nat::NativeArgs ca; ca.push_entity(me); ca.push_bool(true);
        NatVec3 spot = nat::invoke_vec3(g_base, kNatGetEntityCoordsRva, ca);
        nat::NativeArgs ha; ha.push_entity(me);
        float hdg = nat::invoke_f32(g_base, kNatGetEntityHeadingRva, ha, 0.0f);
        nat::NativeArgs fa; fa.push_entity(me);
        NatVec3 fwd = nat::invoke_vec3(g_base, kNatGetForwardVecRva, fa);

        // Unfreeze, make visible, clear tasks, place beside player
        nat::NativeArgs fz; fz.push_entity(target); fz.push_bool(false);
        nat::invoke_void(g_base, kNatFreezeEntityRva, fz);
        nat::NativeArgs vs; vs.push_entity(target); vs.push_bool(true);
        nat::invoke_void(g_base, kNatSetEntityVisibleRva, vs);
        nat::NativeArgs ct; ct.push_entity(target); ct.push_bool(false); ct.push_bool(false);
        nat::invoke_void(g_base, kNatClearTasksImmRva, ct);

        NatVec3 beside{spot.x + fwd.y * 1.5f, spot.y - fwd.x * 1.5f, spot.z, 0.0f};
        nat::NativeArgs tp; tp.push_entity(target); tp.push_vec3(beside);
        tp.push_bool(true); tp.push_bool(true); tp.push_bool(false); tp.push_f32(-1.0f);
        nat::invoke_void(g_base, kNatSetEntityCoordsNoOffRva, tp);
        nat::NativeArgs sh; sh.push_entity(target); sh.push_f32(hdg);
        nat::invoke_void(g_base, kNatSetEntityHeadingRva, sh);

        g_swap_pending = {true, me, target, spot, hdg, GetTickCount64() + 300, 1};
        g_swap_pending_flag.store(true, std::memory_order_release);
        refresh_script_tick_need();
        res = {true, std::string("Swapping to ") + target_name + "..."};
    }, 350);
    return res;
}

static void tick_run_speed_and_jump(const ScriptEntity& se, float dt) {
    if (!se.valid()) return;
    dt = std::clamp(dt, 0.001f, 0.1f);

    // Run Speed multiplier (1.0x..5.0x)
    int ridx = g_run_speed_idx.load(std::memory_order_relaxed);
    if (ridx > 0) {
        float mult = run_speed_preset_value(ridx);
        nat::NativeArgs mr; mr.push_entity(se); mr.push_f32(std::min(mult, 1.15f));
        nat::invoke_void(g_base, kNatSetMoveRateRva, mr);

        nat::NativeArgs e1; e1.push_entity(se);
        bool on_foot = nat::invoke_bool(g_base, kNatIsPedOnFootRva, e1);
        bool in_air  = nat::invoke_bool(g_base, kNatIsEntityInAirRva, e1);
        bool rag     = nat::invoke_bool(g_base, kNatIsPedRagdollRva, e1);
        bool swim    = nat::invoke_bool(g_base, kNatIsPedSwimmingRva, e1);
        bool climb   = nat::invoke_bool(g_base, kNatIsPedClimbingRva, e1);

        g_run_boost.since_push += dt;
        if (!on_foot || in_air || rag || swim || climb) {
            g_run_boost.integ = 0.0f; g_run_boost.ramp = 0.0f;
            if (in_air && g_run_boost.since_push < 0.6f) {
                nat::NativeArgs va; va.push_entity(se); va.push_bool(false);
                NatVec3 v = nat::invoke_vec3(g_base, kNatGetSpeedVecRva, va);
                float hs = std::hypot(v.x, v.y);
                if (hs > g_run_boost.ground_spd + 0.5f && hs > 0.1f) {
                    float k = g_run_boost.ground_spd / hs;
                    nat::NativeArgs sv; sv.push_entity(se); sv.push_vec3({v.x * k, v.y * k, v.z, 0.0f});
                    nat::invoke_void(g_base, kNatSetEntityVelRva, sv);
                }
            }
        } else {
            nat::NativeArgs va; va.push_entity(se); va.push_bool(false);
            NatVec3 v = nat::invoke_vec3(g_base, kNatGetSpeedVecRva, va);
            float hs = std::hypot(v.x, v.y);
            float base_s = nat::invoke_bool(g_base, kNatIsPedSprintingRva, e1) ? 7.0f
                         : nat::invoke_bool(g_base, kNatIsPedRunningRva, e1) ? 4.5f
                         : nat::invoke_bool(g_base, kNatIsPedWalkingRva, e1) ? 1.6f : 0.0f;
            if (base_s > 0.0f && hs >= 0.5f * base_s) {
                float target = base_s * mult;
                g_run_boost.ground_spd = std::min(hs, target);
                float ff = (target - base_s) / 0.8f;
                g_run_boost.integ = std::clamp(g_run_boost.integ + 2.5f * (target - hs) * dt / 0.8f, -ff, 70.0f);
                g_run_boost.ramp = std::min(1.0f, g_run_boost.ramp + dt / 0.3f);
                float force = std::clamp((ff + g_run_boost.integ) * g_run_boost.ramp, 0.0f, 70.0f);
                if (force > 0.0f) {
                    NatVec3 fw = nat::invoke_vec3(g_base, kNatGetForwardVecRva, e1);
                    float lx = (v.x * fw.y - v.y * fw.x) / hs;
                    float ly = (v.x * fw.x + v.y * fw.y) / hs;
                    nat::NativeArgs fa;
                    fa.push_entity(se); fa.push_i32(1);
                    fa.push_vec3({lx * force, ly * force, 0.0f, 0.0f});
                    fa.push_vec3({0.0f, 0.0f, 0.0f, 0.0f});
                    fa.push_i32(0);
                    fa.push_bool(true); fa.push_bool(true); fa.push_bool(true);
                    fa.push_bool(false); fa.push_bool(true);
                    nat::invoke_void(g_base, kNatApplyForceRva, fa);
                    g_run_boost.since_push = 0.0f;
                }
            } else {
                g_run_boost.integ = 0.0f; g_run_boost.ramp = 0.0f;
            }
        }
    }

    // Super Jump (5m..50m)
    int jidx = g_super_jump_idx.load(std::memory_order_relaxed);
    if (jidx > 0) {
        float height = super_jump_preset_value(jidx);
        nat::NativeArgs e1; e1.push_entity(se);
        if (!g_jump.active) {
            if (nat::invoke_bool(g_base, kNatIsPedJumpingRva, e1) && nat::invoke_bool(g_base, kNatIsPedOnFootRva, e1)) {
                g_jump.active = true; g_jump.lifted = false; g_jump.in_air = 0.0f; g_jump.landed = 0.0f;
                g_jump.ent = se;
                nat::NativeArgs ca; ca.push_entity(se); ca.push_bool(true);
                g_jump.top_z = nat::invoke_vec3(g_base, kNatGetEntityCoordsRva, ca).z;
                apply_ragdoll_state(se, true);
            }
        } else {
            bool in_air = nat::invoke_bool(g_base, kNatIsEntityInAirRva, e1);
            apply_ragdoll_state(se, true);
            if (!g_jump.lifted) {
                if (in_air) {
                    g_jump.in_air += dt;
                    nat::NativeArgs va; va.push_entity(se); va.push_bool(false);
                    NatVec3 v = nat::invoke_vec3(g_base, kNatGetSpeedVecRva, va);
                    float up = std::sqrt(2.0f * kGravity * height);
                    if (v.z < up) {
                        nat::NativeArgs sv; sv.push_entity(se); sv.push_vec3({v.x, v.y, up, 0.0f});
                        nat::invoke_void(g_base, kNatSetEntityVelRva, sv);
                    }
                    if (g_jump.in_air >= 0.12f) g_jump.lifted = true;
                } else if (!nat::invoke_bool(g_base, kNatIsPedJumpingRva, e1)) {
                    g_jump.active = false;
                    if (!g_no_ragdoll.load(std::memory_order_relaxed)) apply_ragdoll_state(se, false);
                }
            } else if (in_air) {
                nat::NativeArgs ca; ca.push_entity(se); ca.push_bool(true);
                g_jump.top_z = std::max(g_jump.top_z, nat::invoke_vec3(g_base, kNatGetEntityCoordsRva, ca).z);
                g_jump.landed = 0.0f;
            } else {
                g_jump.landed += dt;
                if (g_jump.landed >= 0.35f) {
                    g_jump.active = false;
                    if (!g_no_ragdoll.load(std::memory_order_relaxed)) apply_ragdoll_state(se, false);
                }
            }
        }
    }
}

// Executed directly on GTA VI's script thread ONLY when an active toggle or deferred timer needs it
void on_script_tick() {
    if (!g_bound) return;
    ULONGLONG now = GetTickCount64();

    // 1. Non-blocking body switch completion watcher (zero Sleep!, polled fast while active)
    if (g_switch_watching.load(std::memory_order_relaxed)) {
        uint8_t still = 0;
        seh::run_guarded([&] { still = reinterpret_cast<BoolNoArgFn>(g_base + kIsSwitchInProgRva)(); });
        if (!still) {
            g_switch_watching.store(false, std::memory_order_release);
            refresh_script_tick_need();
            Logger::write("player: body switch finished naturally after %llu ms",
                          static_cast<unsigned long long>(now - g_switch_start_ms.load(std::memory_order_relaxed)));
        } else {
            int stage = -1;
            seh::run_guarded([&] { stage = reinterpret_cast<GetSwitchStateFn>(g_base + kGetSwitchStateRva)(); });
            if (stage >= 7 || (now - g_switch_start_ms.load(std::memory_order_relaxed)) >= 15000) {
                seh::run_guarded([&] { reinterpret_cast<StopSwitchFn>(g_base + kStopSwitchRva)(); });
                g_switch_watching.store(false, std::memory_order_release);
                refresh_script_tick_need();
                Logger::write("player: body switch completed cleanly (stage=%d, %llu ms)",
                              stage, static_cast<unsigned long long>(now - g_switch_start_ms.load(std::memory_order_relaxed)));
            }
        }
    }

    // 2. Non-blocking Relationship grade update (250 ms after RelSet)
    if (g_rel_pending.active && now >= g_rel_pending.due_ms) {
        g_rel_pending.active = false;
        g_rel_pending_flag.store(false, std::memory_order_release);
        uintptr_t cur_obj = get_rel_object();
        if (cur_obj == g_rel_pending.obj && cur_obj != 0) {
            int grade = relationship_grade_for_points(g_rel_pending.points);
            submit_rel_grade(cur_obj, grade);
            Logger::write("player: relationship grade=%d applied (reads %d%%)", grade, read_relationship_int());
        }
        refresh_script_tick_need();
    }

    // 3. Non-blocking Clear Wanted hold (holds 0 stars for 1s, then restores cap)
    if (g_clear_wanted_active.load(std::memory_order_relaxed)) {
        ScriptEntity se = get_player_script_entity();
        if (now < g_clear_wanted_until_ms) {
            if (se.valid()) {
                nat::NativeArgs clr; clr.push_entity(se);
                nat::invoke_void(g_base, kNatClearWantedLevelRva, clr);
            }
        } else {
            g_clear_wanted_active.store(false, std::memory_order_release);
            if (!g_never_wanted.load(std::memory_order_relaxed)) {
                if (se.valid()) {
                    nat::NativeArgs dis; dis.push_entity(se); dis.push_bool(false);
                    nat::invoke_void(g_base, kNatDisableWantedRva, dis);
                }
                nat::NativeArgs c; c.push_i32(g_clear_wanted_prev_cap);
                nat::invoke_void(g_base, kNatSetMaxWantedRva, c);
            }
            refresh_script_tick_need();
        }
    }

    // 4. Non-blocking Swap Character state machine (zero Sleep!)
    if (g_swap_pending.active && now >= g_swap_pending.due_ms) {
        if (g_swap_pending.phase == 1) {
            nat::NativeArgs sw;
            sw.push_i32(0);
            sw.push_entity(g_swap_pending.target);
            sw.push_bool(false); sw.push_bool(false); sw.push_bool(false);
            nat::invoke_bool(g_base, kNatChangePlayerPedRva, sw, false);
            g_swap_pending.phase = 2;
            g_swap_pending.due_ms = now + 200;
        } else {
            g_swap_pending.active = false;
            g_swap_pending_flag.store(false, std::memory_order_release);
            nat::NativeArgs tp1; tp1.push_entity(g_swap_pending.target); tp1.push_vec3(g_swap_pending.spot);
            tp1.push_bool(true); tp1.push_bool(true); tp1.push_bool(false); tp1.push_f32(-1.0f);
            nat::invoke_void(g_base, kNatSetEntityCoordsNoOffRva, tp1);
            nat::NativeArgs sh; sh.push_entity(g_swap_pending.target); sh.push_f32(g_swap_pending.heading);
            nat::invoke_void(g_base, kNatSetEntityHeadingRva, sh);
            NatVec3 side{g_swap_pending.spot.x - 2.5f, g_swap_pending.spot.y, g_swap_pending.spot.z, 0.0f};
            nat::NativeArgs tp0; tp0.push_entity(g_swap_pending.from); tp0.push_vec3(side);
            tp0.push_bool(true); tp0.push_bool(true); tp0.push_bool(false); tp0.push_f32(-1.0f);
            nat::invoke_void(g_base, kNatSetEntityCoordsNoOffRva, tp0);
            refresh_script_tick_need();
            Logger::write("player: swap_character completed cleanly");
        }
    }

    // 4b. Non-blocking MetaPed Look equip poller (streams & equips DefaultLook with zero Sleep!)
    if (g_pending_look.active) {
        if (g_looks_faulted || (now - g_pending_look.start_ms) >= 8500) {
            g_pending_look.active = false;
            g_pending_look_flag.store(false, std::memory_order_release);
            refresh_script_tick_need();
            Logger::write("player: look #%d timed out or faulted", g_pending_look.look_idx + 1);
        } else {
            using LookResolvePedFn  = uintptr_t(__fastcall*)(const void*);
            using LookIsResidentFn  = uint8_t(__fastcall*)(const uint8_t*);
            using LookOutfitRecFn   = uintptr_t(__fastcall*)(const uint8_t*);
            using LookDirectEquipFn = uint8_t(__fastcall*)(uintptr_t, const uint8_t*, uint8_t, uint64_t, const LookDelegate*, const LookDelegate*);
            using LookReqAssetFn    = uint8_t*(__fastcall*)(uint8_t*, const uint8_t*, uint8_t, const Vec4*, const LookDelegate*, const LookDelegate*);

            uintptr_t ped = 0;
            uintptr_t cur_mi = 0;
            alignas(16) uint64_t ref[2] = {g_pending_look.ped_ent.a, g_pending_look.ped_ent.b};
            if (!seh::run_guarded([&] { ped = reinterpret_cast<LookResolvePedFn>(g_base + kLookResolvePedRva)(ref); }) ||
                !ped || !rpm_copy(ped + 0x20, &cur_mi, sizeof(cur_mi)) || cur_mi != g_pending_look.model_record) {
                g_pending_look.active = false;
                g_pending_look_flag.store(false, std::memory_order_release);
                refresh_script_tick_need();
            } else {
                uint8_t res = 0;
                seh::run_guarded([&] { res = reinterpret_cast<LookIsResidentFn>(g_base + kLookIsResidentRva)(g_pending_look.key); });
                if (!res && now >= g_pending_look.next_ask_ms) {
                    g_pending_look.next_ask_ms = now + 1000;
                    alignas(16) uint8_t out_key[16]{};
                    alignas(16) Vec4 zero_pos{0.0f, 0.0f, 0.0f, 0.0f};
                    alignas(16) LookDelegate none[2]{};
                    seh::run_guarded([&] {
                        reinterpret_cast<LookReqAssetFn>(g_base + kLookRequestAssetRva)(
                            out_key, g_pending_look.key, 0u, &zero_pos, &none[0], &none[1]);
                    });
                }
                if (res || now >= g_pending_look.next_try_ms) {
                    g_pending_look.next_try_ms = now + 250;
                    uintptr_t rec = 0;
                    uint64_t stamp = 0;
                    uint8_t equipped = 0;
                    if (seh::run_guarded([&] { rec = reinterpret_cast<LookOutfitRecFn>(g_base + kLookOutfitRecordRva)(g_pending_look.key); }) &&
                        rec >= 0x10000u && rpm_copy(rec + 0x3D8, &stamp, sizeof(stamp))) {
                        alignas(16) LookDelegate none[2]{};
                        seh::run_guarded([&] {
                            equipped = reinterpret_cast<LookDirectEquipFn>(g_base + kLookDirectEquipRva)(
                                ped, g_pending_look.key, 2u, stamp, &none[0], &none[1]);
                        });
                    }
                    if (equipped) {
                        Logger::write("player: MetaPed look #%d/%d equipped after %llu ms",
                                      g_pending_look.look_idx + 1, g_pending_look.total_looks,
                                      static_cast<unsigned long long>(now - g_pending_look.start_ms));
                        g_pending_look.active = false;
                        g_pending_look_flag.store(false, std::memory_order_release);
                        refresh_script_tick_need();
                    }
                }
            }
        }
    }

    // Fast-tick (~16 ms) ONLY for frame-sensitive toggles
    if (needs_fast_tick()) {
        float dt = (g_last_fast_tick_ms > 0) ? float(now - g_last_fast_tick_ms) / 1000.0f : 0.016f;
        g_last_fast_tick_ms = now;
        ScriptEntity se = get_player_script_entity();
        if (se.valid()) {
            if (g_no_ragdoll.load(std::memory_order_relaxed)) apply_ragdoll_state(se, true);
            if (g_everyone_ignore.load(std::memory_order_relaxed)) {
                nat::NativeArgs b; b.push_bool(true);
                nat::invoke_void(g_base, kNatBlockAmbientRva, b);
                nat::invoke_void(g_base, kNatNoShockingRva);
            }
            if (g_run_speed_idx.load(std::memory_order_relaxed) > 0 || g_super_jump_idx.load(std::memory_order_relaxed) > 0) {
                tick_run_speed_and_jump(se, dt);
            }
        }
    }

    // 5. Infinite Focus & Stamina every 250 ms
    if (g_inf_focus_stamina.load(std::memory_order_relaxed) && (now - g_last_focus_tick_ms >= 250)) {
        g_last_focus_tick_ms = now;
        uintptr_t ped = get_local_ped();
        if (ped && !is_ped_dead_or_dying(ped)) {
            seh::run_guarded([&] {
                reinterpret_cast<RestorePedStaminaFn>(g_base + kRestorePedStaminaRva)(ped, 100.0f);
                if (reinterpret_cast<IsSpecAbilEnabledFn>(g_base + kIsSpecAbilEnabledRva)(ped, 0)) {
                    reinterpret_cast<ChargeSpecAbilFn>(g_base + kChargeSpecAbilRva)(ped, 0, 100.0f, 1u, 0u);
                }
            });
        }
    }

    // 6. Per-weapon Infinite Ammo maintenance every 400 ms
    if (!g_inf_ammo_weapons.empty() && (now - g_last_ammo_tick_ms >= 400)) {
        g_last_ammo_tick_ms = now;
        uintptr_t ped = get_local_ped();
        if (ped && !is_ped_dead_or_dying(ped)) {
            ScriptEntity se = get_player_script_entity();
            uint32_t cur_w = get_current_weapon_hash(se);
            if (cur_w && cur_w != kUnarmedWeapon && is_weapon_in_inf_list(cur_w)) {
                seh::run_guarded([&] {
                    reinterpret_cast<SetPedInfAmmoFn>(g_base + kSetPedInfiniteAmmoInnerRva)(&se, 1u, cur_w);
                });
                top_up_weapon_ammo(ped, se, cur_w);
            }
        }
    }

    // 7. Slow (~500 ms) maintenance toggles
    if (now - g_last_slow_tick_ms >= 500) {
        g_last_slow_tick_ms = now;
        uintptr_t ped = get_local_ped();
        if (ped && !is_ped_dead_or_dying(ped)) {
            ScriptEntity se = get_player_script_entity();
            if (g_always_max_health.load(std::memory_order_relaxed)) {
                apply_invincible_flags(ped, true);
                int hp = read_ped_health_int(ped);
                int mx = read_ped_max_health_int(ped);
                if (mx > 0 && hp >= 0 && hp < mx) fill_ped_health_and_vitals(ped, false);
            }
            if (g_no_reload.load(std::memory_order_relaxed) && se.valid()) {
                nat::NativeArgs a; a.push_entity(se); a.push_bool(true);
                nat::invoke_void(g_base, kNatSetInfAmmoClipRva, a);
            }
            if (g_no_bike_ejection.load(std::memory_order_relaxed) && se.valid()) {
                nat::NativeArgs a; a.push_entity(se); a.push_i32(1);
                nat::invoke_void(g_base, kNatSetKnockedOffVehRva, a);
            }
            if (g_never_wanted.load(std::memory_order_relaxed) && se.valid()) {
                nat::NativeArgs c0; c0.push_i32(0);
                nat::invoke_void(g_base, kNatSetMaxWantedRva, c0);
                nat::NativeArgs d; d.push_entity(se); d.push_bool(true);
                nat::invoke_void(g_base, kNatDisableWantedRva, d);
                nat::NativeArgs clr; clr.push_entity(se);
                nat::invoke_void(g_base, kNatClearWantedLevelRva, clr);
            }
            if (g_police_ignore.load(std::memory_order_relaxed) && se.valid()) {
                nat::NativeArgs a; a.push_entity(se); a.push_bool(true);
                nat::invoke_void(g_base, kNatPoliceIgnoreRva, a);
            }
            if (g_everyone_ignore.load(std::memory_order_relaxed) && se.valid()) {
                nat::NativeArgs a; a.push_entity(se); a.push_bool(true);
                nat::invoke_void(g_base, kNatEveryoneIgnoreRva, a);
            }
        }
    }
}

PlayerResult apply_fitness_preset(int preset_idx) {
    if (!g_bound) return {false, "Player module not bound"};
    preset_idx = std::clamp(preset_idx, 0, kFitnessPresetCount - 1);
    set_fitness_preset(preset_idx);

    // Step 1: Identify character on script thread (fast)
    uint32_t ch = 0;
    int who = -1;
    bool active_world = dispatch::run_sync([&] {
        uintptr_t ped = get_local_ped();
        if (!ped) return;
        ch = get_active_char_hash();
        who = char_hash_to_who(ch);
    }, 300);
    if (!active_world) return {false, "Game world not active — unpause first"};
    if (who < 0) return {false, "Play as Jason or Lucia to change fitness"};

    // Step 2: Scan Story VM arena on our UI/worker thread (never blocks game frame!)
    LocatedPhysique loc = locate_physique_once(who);
    const FitnessSpec spec = fitness_spec_for_preset(who, preset_idx);

    // Step 3: Apply snapshot + mutations + guarded switch atomically on the script thread
    PlayerResult res{false, "Game world not active"};
    dispatch::run_sync([&] {
        uintptr_t ped = get_local_ped();
        if (!ped) { res = {false, "No active player character"}; return; }
        const int cid = get_character_id(ch);

        // Save Undo snapshot before editing
        FitnessSnapshot snap{};
        if (loc.found && !loc.ambiguous) {
            snap.valid        = true;
            snap.body         = loc.rec.body;
            snap.weight       = loc.rec.weight;
            snap.str_level    = loc.rec.strength.level;
            snap.str_points   = loc.rec.strength.points;
            snap.str_sessions = loc.rec.strength.sessions;
            snap.crd_level    = loc.rec.cardio.level;
            snap.crd_points   = loc.rec.cardio.points;
            snap.crd_sessions = loc.rec.cardio.sessions;
            snap.foc_level    = loc.rec.focus_level;
            snap.foc_points   = loc.rec.focus_points;
        }
        if (cid >= 0) {
            snap.valid            = true;
            snap.muscle_rank      = get_char_attr(cid, kAttrMuscle);
            snap.weight_rank      = get_char_attr(cid, kAttrWeight);
            snap.max_health_rank  = get_char_attr(cid, kAttrMaxHealth);
            snap.max_stamina_rank = get_char_attr(cid, kAttrMaxStamina);
        }
        if (snap.valid) {
            g_undo[who] = snap;
            persist_now();
        }

        // Apply Muscle & Weight attributes on character + live ped
        if (cid >= 0) {
            set_char_and_ped_attr(cid, ped, kAttrMuscle, spec.muscle_rank);
            set_char_and_ped_attr(cid, ped, kAttrWeight, spec.weight_rank);
        }

        bool vm_updated = false;
        RedressStatus redress = RedressStatus::Failed;
        if (loc.found && !loc.ambiguous) {
            const uintptr_t field_base = loc.physique_addr + sizeof(uintptr_t);
            const PhysiqueRecord old_rec = loc.rec;

            const int32_t old_bw[2] = {old_rec.body, old_rec.weight};
            const int32_t new_bw[2] = {spec.body_type, spec.weight_tier};
            if (old_bw[0] != new_bw[0] || old_bw[1] != new_bw[1]) {
                wpm_replace(field_base + offsetof(PhysiqueRecord, body), old_bw, new_bw, sizeof(new_bw));
            }
            const int32_t zero_wp = 0;
            const float zero_wc = 0.0f;
            if (old_rec.weight_points != 0) wpm_replace(field_base + offsetof(PhysiqueRecord, weight_points), &old_rec.weight_points, &zero_wp, sizeof(zero_wp));
            if (old_rec.weight_change != 0.0f) wpm_replace(field_base + offsetof(PhysiqueRecord, weight_change), &old_rec.weight_change, &zero_wc, sizeof(zero_wc));

            const SkillVal want_str{spec.strength_level, 0, 0};
            const SkillVal want_crd{spec.cardio_level, 0, 0};
            const int32_t old_foc[2]  = {old_rec.focus_level, old_rec.focus_points};
            const int32_t want_foc[2] = {spec.focus_level, 0};
            if (old_rec.strength.level != want_str.level || old_rec.strength.points != 0 || old_rec.strength.sessions != 0)
                wpm_replace(field_base + offsetof(PhysiqueRecord, strength), &old_rec.strength, &want_str, sizeof(want_str));
            if (old_rec.cardio.level != want_crd.level || old_rec.cardio.points != 0 || old_rec.cardio.sessions != 0)
                wpm_replace(field_base + offsetof(PhysiqueRecord, cardio), &old_rec.cardio, &want_crd, sizeof(want_crd));
            if (old_foc[0] != want_foc[0] || old_foc[1] != want_foc[1])
                wpm_replace(field_base + offsetof(PhysiqueRecord, focus_level), old_foc, want_foc, sizeof(want_foc));

            if (cid >= 0) {
                int str_steps = std::min(spec.strength_level, kTopRegular) - std::min(old_rec.strength.level, kTopRegular);
                if (str_steps != 0) {
                    int old_mh = get_char_attr(cid, kAttrMaxHealth);
                    if (old_mh >= 1 && old_mh <= kAttrMaxSane) {
                        set_char_and_ped_attr(cid, ped, kAttrMaxHealth, std::clamp(old_mh + str_steps * kRewardPerLevel, 1, kAttrMaxSane));
                    }
                }
                int crd_steps = std::min(spec.cardio_level, kTopRegular) - std::min(old_rec.cardio.level, kTopRegular);
                if (crd_steps != 0) {
                    int old_ms = get_char_attr(cid, kAttrMaxStamina);
                    if (old_ms >= 1 && old_ms <= kAttrMaxSane) {
                        set_char_and_ped_attr(cid, ped, kAttrMaxStamina, std::clamp(old_ms + crd_steps * kRewardPerLevel, 1, kAttrMaxSane));
                    }
                }
            }

            sync_training_stat(who, 0xBA36579Au, spec.strength_level);
            sync_training_stat(who, 0x151FA137u, spec.cardio_level);
            sync_training_stat(who, 0xE391E9E5u, spec.focus_level);
            vm_updated = true;
            redress = queue_physique_redress(loc);
        }

        fill_ped_health_and_vitals(ped, false);
        top_up_focus_on_script(ped);

        std::string skip_why;
        bool switched = false;
        if (redress == RedressStatus::Queued) {
            switched = start_guarded_body_switch(ped, skip_why);
        } else if (redress == RedressStatus::Held) {
            skip_why = "body held by story";
        }

        std::string who_s = who_name(who);
        std::string msg;
        if (vm_updated && switched) {
            msg = who_s + ": " + spec.label + " applied (refreshing body...)";
        } else if (vm_updated) {
            msg = who_s + ": " + spec.label + " saved (" + (skip_why.empty() ? "updates on sleep/reload" : skip_why + " — updates later") + ")";
        } else if (cid >= 0) {
            msg = who_s + ": Muscle " + std::to_string(spec.muscle_rank) + " / Weight " + std::to_string(spec.weight_rank) + " applied";
        } else {
            res = {false, "Fitness data not ready — try in free roam"};
            return;
        }
        Logger::write("player: apply_fitness_preset(%d) -> %s", preset_idx, msg.c_str());
        res = {true, msg};
    }, 400);
    return res;
}

PlayerResult undo_last_fitness() {
    if (!g_bound) return {false, "Player module not bound"};

    uint32_t ch = 0;
    int who = -1;
    if (!dispatch::run_sync([&] {
        if (!get_local_ped()) return;
        ch = get_active_char_hash();
        who = char_hash_to_who(ch);
    }, 300)) {
        return {false, "Game world not active — unpause first"};
    }
    if (who < 0) return {false, "Play as Jason or Lucia to undo fitness"};
    if (!g_undo[who].valid) return {false, std::string("No saved fitness backup for ") + who_name(who)};

    const FitnessSnapshot snap = g_undo[who];
    LocatedPhysique loc = locate_physique_once(who);

    PlayerResult res{false, "Game world not active"};
    dispatch::run_sync([&] {
        uintptr_t ped = get_local_ped();
        if (!ped) { res = {false, "No active player character"}; return; }
        const int cid = get_character_id(ch);

        if (cid >= 0) {
            if (snap.muscle_rank >= 0 && snap.muscle_rank <= 100) set_char_and_ped_attr(cid, ped, kAttrMuscle, snap.muscle_rank);
            if (snap.weight_rank >= 0 && snap.weight_rank <= 100) set_char_and_ped_attr(cid, ped, kAttrWeight, snap.weight_rank);
            if (snap.max_health_rank >= 1 && snap.max_health_rank <= kAttrMaxSane) set_char_and_ped_attr(cid, ped, kAttrMaxHealth, snap.max_health_rank);
            if (snap.max_stamina_rank >= 1 && snap.max_stamina_rank <= kAttrMaxSane) set_char_and_ped_attr(cid, ped, kAttrMaxStamina, snap.max_stamina_rank);
        }

        RedressStatus redress = RedressStatus::Failed;
        if (loc.found && !loc.ambiguous) {
            const uintptr_t field_base = loc.physique_addr + sizeof(uintptr_t);
            const PhysiqueRecord cur = loc.rec;
            const int32_t old_bw[2] = {cur.body, cur.weight};
            const int32_t new_bw[2] = {snap.body, snap.weight};
            wpm_replace(field_base + offsetof(PhysiqueRecord, body), old_bw, new_bw, sizeof(new_bw));

            const SkillVal want_str{snap.str_level, snap.str_points, snap.str_sessions};
            const SkillVal want_crd{snap.crd_level, snap.crd_points, snap.crd_sessions};
            const int32_t old_foc[2]  = {cur.focus_level, cur.focus_points};
            const int32_t want_foc[2] = {snap.foc_level, snap.foc_points};
            wpm_replace(field_base + offsetof(PhysiqueRecord, strength), &cur.strength, &want_str, sizeof(want_str));
            wpm_replace(field_base + offsetof(PhysiqueRecord, cardio), &cur.cardio, &want_crd, sizeof(want_crd));
            wpm_replace(field_base + offsetof(PhysiqueRecord, focus_level), old_foc, want_foc, sizeof(want_foc));

            sync_training_stat(who, 0xBA36579Au, snap.str_level);
            sync_training_stat(who, 0x151FA137u, snap.crd_level);
            sync_training_stat(who, 0xE391E9E5u, snap.foc_level);
            redress = queue_physique_redress(loc);
        }

        std::string skip_why;
        bool switched = (redress == RedressStatus::Queued) && start_guarded_body_switch(ped, skip_why);
        std::string msg = std::string(who_name(who)) + ": Restored previous fitness" +
                          (switched ? " (refreshing body...)" : " (updates on sleep/reload)");
        Logger::write("player: undo_last_fitness -> %s", msg.c_str());
        res = {true, msg};
    }, 400);
    return res;
}

PlayerResult wear_random_saved_outfit() {
    if (!g_bound) return {false, "Player module not bound"};
    PlayerResult res{false, "Game world not active — unpause first"};
    dispatch::run_sync([&] {
        uintptr_t ped = get_local_ped();
        if (!ped) { res = {false, "No active player character"}; return; }
        if (is_screen_fading_or_out() || is_ped_dead_or_dying(ped)) {
            res = {false, "Cannot change outfit during fade or while down"};
            return;
        }
        uint32_t ch = get_active_char_hash();
        int who = char_hash_to_who(ch);
        if (who < 0) { res = {false, "Play as Jason or Lucia to wear a saved outfit"}; return; }

        auto populated = read_populated_saved_outfits(ch);
        if (populated.empty()) {
            res = {false, std::string("No saved outfits for ") + who_name(who) + " — save outfits at a wardrobe first"};
            return;
        }

        std::vector<uint32_t> hashes;
        hashes.reserve(populated.size());
        for (const auto& s : populated) hashes.push_back(s.slot_hash);

        uint32_t active_slot = get_active_outfit_slot(ch);
        std::mt19937_64 rng(GetTickCount64() ^ (uint64_t(GetCurrentProcessId()) << 17) ^ (++g_outfit_rng_counter * 0x9E3779B97F4A7C15ULL));
        uint32_t chosen_hash = pick_random_saved_slot(hashes, active_slot, g_last_picked_outfit_slot, rng());

        const PopulatedSavedSlot* chosen = nullptr;
        for (const auto& s : populated) if (s.slot_hash == chosen_hash) { chosen = &s; break; }
        if (!chosen) { res = {false, "Failed to pick a saved outfit"}; return; }

        bool ok = seh::run_guarded([&] {
            reinterpret_cast<EquipSavedOutfitFn>(g_base + kEquipSavedOutfitRva)(ch, chosen->slot_hash, 0u, 0u);
            reinterpret_cast<SetActiveOutfitSlotFn>(g_base + kSetActiveOutfitSlotRva)(ch, chosen->slot_hash, 0u, 1u);
            reinterpret_cast<SetOutfitDirtyFlagFn>(g_base + kSetOutfitDirtyFlagRva)(ch, 0u);
        });
        if (!ok) { res = {false, "Engine fault while equipping saved outfit"}; return; }

        g_last_picked_outfit_slot = chosen->slot_hash;
        char buf[128];
        std::snprintf(buf, sizeof(buf), "%s: Equipped Saved Outfit #%d (%u items, %zu saved)",
                      who_name(who), chosen->display_index, chosen->garment_count, populated.size());
        Logger::write("player: wear_random_saved_outfit char=%08X slot=%08X count=%zu", ch, chosen->slot_hash, populated.size());
        res = {true, buf};
    }, 400);
    return res;
}

namespace {

std::vector<PopulatedSavedSlot> read_all_populated_outfits(uint32_t char_hash) {
    std::vector<PopulatedSavedSlot> out;
    if (!g_bound || !char_hash) return out;
    uint16_t char_count = 0;
    uintptr_t char_arr = 0;
    if (!rpm_copy(g_base + kSavedOutfitsCntRva, &char_count, sizeof(char_count)) ||
        !rpm_copy(g_base + kSavedOutfitsArrRva, &char_arr, sizeof(char_arr)) ||
        char_count == 0 || char_count > 16 || char_arr < 0x10000u) return out;

    uintptr_t char_entry = 0;
    for (uint16_t i = 0; i < char_count; ++i) {
        uint32_t h = 0;
        uintptr_t cand = char_arr + size_t(i) * 0x948;
        if (rpm_copy(cand, &h, sizeof(h)) && h == char_hash) { char_entry = cand; break; }
    }
    if (!char_entry) return out;

    uintptr_t slot_arr = 0;
    uint16_t slot_count = 0;
    if (!rpm_copy(char_entry + 0x10, &slot_arr, sizeof(slot_arr)) ||
        !rpm_copy(char_entry + 0x18, &slot_count, sizeof(slot_count)) ||
        slot_arr < 0x10000u || slot_count == 0 || slot_count > 128) return out;

    auto resolve_inv = reinterpret_cast<ResolveLookInvFn>(g_base + kResolveLookInvRva);
    int idx = 0;
    for (uint16_t j = 0; j < slot_count; ++j) {
        SavedOutfitSlot sl{};
        if (!rpm_copy(slot_arr + size_t(j) * sizeof(SavedOutfitSlot), &sl, sizeof(sl))) continue;
        if (!sl.slot_hash || (sl.look_inv_handle & 0xFFFFu) == 0xFFFFu) continue;
        if (sl.wardrobe_name == kOutfitLabelUndressed) continue;
        uintptr_t look_inv = 0;
        if (!seh::run_guarded([&] { look_inv = resolve_inv(sl.look_inv_handle); }) || look_inv < 0x10000u) continue;
        uint32_t garment_count = 0;
        if (!rpm_copy(look_inv + 0x04, &garment_count, sizeof(garment_count)) || garment_count == 0 || garment_count > 256) continue;
        ++idx;
        out.push_back({sl.slot_hash, sl.wardrobe_name, garment_count, idx});
    }
    return out;
}

uint64_t read_tls_slots_ptr() {
    uint64_t slots = 0;
#if defined(_MSC_VER)
    slots = __readgsqword(0x58);
#else
    __asm__ volatile("movq %%gs:0x58, %0" : "=r"(slots));
#endif
    return slots;
}

template <typename T>
T vm_read(uintptr_t addr) {
    T val{};
    rpm_copy(addr, &val, sizeof(val));
    return val;
}

uintptr_t vm_import_program(uintptr_t root, uint32_t name) {
    if (!root) return 0;
    if (vm_read<uint32_t>(root + 0x10) == name) return root;
    const auto table = vm_read<uintptr_t>(root + 0x148);
    const auto count = vm_read<uint32_t>(root + 0x144);
    if (!table || count > 512) return 0;
    for (uint32_t i = 0; i < count; ++i) {
        const auto entry = table + 24ull * i;
        if (vm_read<uint32_t>(entry + 8) != name) continue;
        const auto prog = vm_read<uintptr_t>(entry);
        if (vm_read<uint32_t>(prog + 0x10) == name) return prog;
    }
    return 0;
}

struct StoryScriptCtx { uintptr_t thread = 0, shared = 0, root = 0; };

StoryScriptCtx find_story_script() {
    constexpr uint32_t kShared = 0x08D17348u;
    const uint64_t slots = read_tls_slots_ptr();
    if (!slots) return {};
    for (unsigned i = 0; i < 128; ++i) {
        const auto block = vm_read<uintptr_t>(slots + i * sizeof(uintptr_t));
        if (!block) continue;
        const auto thread = vm_read<uintptr_t>(block + 0x1478);
        if (!thread) continue;
        const auto root = vm_read<uintptr_t>(thread + 0x20);
        const auto shared = vm_import_program(root, kShared);
        if (!shared || vm_read<uint32_t>(shared + 0x24) != 0x07AF8090u ||
            vm_read<uint32_t>(shared + 0xF8) != 0x009D2547u) continue;
        if (vm_import_program(root, 0x17CA1D94u) && vm_import_program(root, 0x0E8E47D1u)) {
            return {thread, shared, root};
        }
    }
    return {};
}

uintptr_t vm_alloc_base(uintptr_t ptr) {
    MEMORY_BASIC_INFORMATION mbi{};
    return (ptr && VirtualQuery(reinterpret_cast<const void*>(ptr), &mbi, sizeof(mbi)))
        ? reinterpret_cast<uintptr_t>(mbi.AllocationBase) : 0;
}

uintptr_t vm_type_record(uintptr_t program, uint32_t index, uint64_t hash) {
    if (!program) return 0;
    const auto table = vm_read<uintptr_t>(program + 0x30);
    if (!table || vm_read<uint32_t>(program + 0x28) <= index) return 0;
    const auto type = table + 0x88ull * index;
    return (vm_read<uint64_t>(type + 0x10) == hash &&
            vm_read<uint32_t>(type + 0x1C) == index &&
            vm_read<uintptr_t>(type + 0x50) == program) ? type : 0;
}

struct WardrobeCtrlSearch { uintptr_t controller = 0; bool story_owned = false; };

WardrobeCtrlSearch find_wardrobe_controller(uintptr_t image, StoryScriptCtx script) {
    constexpr uint64_t kObjTypeMask = 0x00FFFFFFFFFFFFFFull;
    constexpr uint32_t kSharedStory = 0xC3607FD5u;
    const auto type = vm_type_record(script.shared, 0x1BFF, 0x3EDA3A7ABD0045D0ull);
    if (!type) return {};
    const auto owner_type = vm_type_record(vm_import_program(script.root, kSharedStory), 0x41A, 0xE9B5D96A49B84556ull);
    const auto old_heap = vm_alloc_base(vm_read<uintptr_t>(image + kVmOldHeapRva));
    const auto young_heap = vm_alloc_base(vm_read<uintptr_t>(image + kVmArenaBaseRva));

    std::vector<uint64_t> block(32768);
    uintptr_t controller = 0, story_ctrl = 0;
    unsigned controllers = 0, story_owners = 0, read_fail = 0;
    size_t budget = 32 * 1024 * 1024;

    const uintptr_t heaps[2] = {old_heap, (young_heap == old_heap) ? uintptr_t(0) : young_heap};
    for (uintptr_t heap : heaps) {
        if (!heap) continue;
        MEMORY_BASIC_INFORMATION mbi{};
        uintptr_t cursor = heap;
        while (budget && VirtualQuery(reinterpret_cast<const void*>(cursor), &mbi, sizeof(mbi)) &&
               reinterpret_cast<uintptr_t>(mbi.AllocationBase) == heap) {
            const uintptr_t end = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
            if (end <= cursor) break;
            if (mbi.State == MEM_COMMIT && mbi.Protect == PAGE_READWRITE) {
                while (cursor < end && budget) {
                    const size_t amt = std::min({static_cast<size_t>(end - cursor), budget, block.size() * sizeof(uint64_t)});
                    SIZE_T copied = 0;
                    if (ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(cursor),
                                          block.data(), amt, &copied)) {
                        for (size_t i = 0; i < copied / sizeof(uint64_t); ++i) {
                            const uint64_t obj_type = block[i] & kObjTypeMask;
                            const uintptr_t obj = cursor + i * sizeof(uint64_t);
                            if (obj_type == type) {
                                ++controllers;
                                controller = obj;
                            } else if (owner_type && obj_type == owner_type) {
                                const auto owned = vm_read<uintptr_t>(obj + 0x88);
                                if (owned && (vm_read<uint64_t>(owned) & kObjTypeMask) == type) {
                                    ++story_owners;
                                    story_ctrl = owned;
                                }
                            }
                        }
                    } else {
                        ++read_fail;
                    }
                    cursor += amt;
                    budget -= amt;
                }
            }
            cursor = end;
        }
    }
    const uintptr_t selected = (story_owners == 1) ? story_ctrl : (controllers == 1 ? controller : 0);
    Logger::write("player: wardrobe ctrl search controllers=%u storyOwners=%u budgetLeft=%zu fail=%u",
                  controllers, story_owners, budget, read_fail);
    if (!budget || read_fail || story_owners > 1) return {};
    return {selected, story_owners == 1};
}

struct VmFuncRef { uint32_t offset, padding; uintptr_t program; };
using VmScriptCallFn = void(__fastcall*)(void*, VmFuncRef*, uint32_t, const uint64_t*, uint64_t*, uint32_t);

bool call_story_vm_func(uintptr_t entry, StoryScriptCtx ctx, VmFuncRef* fn,
                        uint32_t argc, const uint64_t* argv, uint32_t retc, uint64_t* retv) {
    uint8_t prev = 0;
    if (!rpm_copy(ctx.thread + 0x10, &prev, 1)) { g_wardrobe_vm_uncertain = true; return false; }
    auto* state = reinterpret_cast<uint8_t*>(ctx.thread + 0x10);
    bool returned = false;
    bool ok = seh::run_guarded([&] {
        *state = 1;
        reinterpret_cast<VmScriptCallFn>(entry)(reinterpret_cast<void*>(ctx.thread), fn, argc, argv, retv, retc);
        returned = (*state == 2);
        *state = prev;
    });
    if (!ok) {
        seh::run_guarded([&] { *state = prev; });
        g_wardrobe_vm_uncertain = true;
        Logger::write("player: wardrobe VM call faulted");
        return false;
    }
    g_wardrobe_vm_uncertain = !returned;
    return returned;
}

} // namespace

PlayerResult change_appearance() {
    if (!g_bound) return {false, "Player module not bound"};
    PlayerResult res{false, "Game world not active — unpause first"};
    dispatch::run_sync([&] {
        uintptr_t ped = get_local_ped();
        if (!ped) { res = {false, "No active player character"}; return; }
        if (is_screen_fading_or_out() || is_ped_dead_or_dying(ped)) {
            res = {false, "Cannot change appearance during fade or while down"};
            return;
        }
        uint32_t ch = get_active_char_hash();
        int who = char_hash_to_who(ch);
        ScriptEntity se = get_player_script_entity();

        // Tier 1: MetaPed built-in Character Looks (works on Jason, Lucia, and NPC models — distinct from saved outfits)
        if (!g_looks_faulted && se.valid()) {
            using LookModelFn       = uintptr_t(__fastcall*)(uint64_t, uint32_t*, uint8_t);
            using LookDefaultFn     = uint8_t*(__fastcall*)(uint8_t*, uint32_t, uint32_t);
            using LookReqAssetFn    = uint8_t*(__fastcall*)(uint8_t*, const uint8_t*, uint8_t, const Vec4*, const LookDelegate*, const LookDelegate*);
            using LookIsResidentFn  = uint8_t(__fastcall*)(const uint8_t*);
            using LookOutfitRecFn   = uintptr_t(__fastcall*)(const uint8_t*);
            using LookDirectEquipFn = uint8_t(__fastcall*)(uintptr_t, const uint8_t*, uint8_t, uint64_t, const LookDelegate*, const LookDelegate*);

            uintptr_t ped_mi = 0;
            uint64_t mkey = get_ped_model_key(ped);
            uint32_t mnum = 0x3FFFFFu;
            uintptr_t rec_mi = 0;
            if (mkey && rpm_copy(ped + 0x20, &ped_mi, sizeof(ped_mi)) && ped_mi >= 0x10000u) {
                bool ok_m = seh::run_guarded([&] {
                    rec_mi = reinterpret_cast<LookModelFn>(g_base + kLookModelInfoRva)(mkey, &mnum, 1u);
                });
                mnum &= 0x3FFFFFu;
                uint32_t filed = 0;
                if (ok_m && rec_mi == ped_mi && mnum != 0x3FFFFFu && rpm_copy(rec_mi + 0x21C, &filed, 4) && filed != 0) {
                    auto it = g_known_looks.find(rec_mi);
                    if (it == g_known_looks.end() || it->second.number != mnum || it->second.filed != filed) {
                        KnownLooks kl{mnum, filed, {}};
                        alignas(16) uint8_t tmp_key[16]{};
                        for (int idx = 0; idx < 128; ++idx) {
                            std::memset(tmp_key, 0, sizeof(tmp_key));
                            if (!seh::run_guarded([&] {
                                reinterpret_cast<LookDefaultFn>(g_base + kLookDefaultLookRva)(tmp_key, mnum, uint32_t(idx));
                            })) break;
                            uint32_t lid = 0, lunder = 0;
                            std::memcpy(&lid, tmp_key, 4);
                            std::memcpy(&lunder, tmp_key + 4, 4);
                            if (!lid || lunder != filed || (idx > 0 && lid == kl.ids.front())) break;
                            kl.ids.push_back(lid);
                        }
                        it = g_known_looks.insert_or_assign(rec_mi, std::move(kl)).first;
                    }

                    const int total_looks = static_cast<int>(it->second.ids.size());
                    if (total_looks >= 2) {
                        std::mt19937_64 rng(GetTickCount64() ^ (++g_outfit_rng_counter * 0x9E3779B97F4A7C15ULL));
                        int pick = static_cast<int>(rng() % static_cast<uint64_t>(total_looks));
                        if (pick == g_last_look_idx) pick = (pick + 1) % total_looks;

                        alignas(16) uint8_t look_key[16]{};
                        if (seh::run_guarded([&] {
                            reinterpret_cast<LookDefaultFn>(g_base + kLookDefaultLookRva)(look_key, mnum, uint32_t(pick));
                        })) {
                            g_last_look_idx = pick;
                            alignas(16) uint8_t out_key[16]{};
                            alignas(16) Vec4 zero_pos{0.0f, 0.0f, 0.0f, 0.0f};
                            alignas(16) LookDelegate none[2]{};
                            seh::run_guarded([&] {
                                reinterpret_cast<LookReqAssetFn>(g_base + kLookRequestAssetRva)(
                                    out_key, look_key, 0u, &zero_pos, &none[0], &none[1]);
                            });

                            uint8_t is_res = 0;
                            seh::run_guarded([&] { is_res = reinterpret_cast<LookIsResidentFn>(g_base + kLookIsResidentRva)(look_key); });
                            uint8_t eq_now = 0;
                            if (is_res) {
                                uintptr_t orec = 0;
                                uint64_t stamp = 0;
                                if (seh::run_guarded([&] { orec = reinterpret_cast<LookOutfitRecFn>(g_base + kLookOutfitRecordRva)(look_key); }) &&
                                    orec >= 0x10000u && rpm_copy(orec + 0x3D8, &stamp, sizeof(stamp))) {
                                    seh::run_guarded([&] {
                                        eq_now = reinterpret_cast<LookDirectEquipFn>(g_base + kLookDirectEquipRva)(
                                            ped, look_key, 2u, stamp, &none[0], &none[1]);
                                    });
                                }
                            }
                            char buf[128];
                            if (eq_now) {
                                g_pending_look.active = false;
                                g_pending_look_flag.store(false, std::memory_order_release);
                                std::snprintf(buf, sizeof(buf), "%s: Changed Appearance -> Built-in Look #%d / %d",
                                              who_name(who), pick + 1, total_looks);
                            } else {
                                g_pending_look = {};
                                g_pending_look.active = true;
                                g_pending_look.ped_ent = se;
                                g_pending_look.model_record = rec_mi;
                                std::memcpy(g_pending_look.key, look_key, 16);
                                g_pending_look.look_idx = pick;
                                g_pending_look.total_looks = total_looks;
                                ULONGLONG now = GetTickCount64();
                                g_pending_look.start_ms = now;
                                g_pending_look.next_ask_ms = now + 1000;
                                g_pending_look.next_try_ms = now + 500;
                                g_pending_look_flag.store(true, std::memory_order_release);
                                refresh_script_tick_need();
                                std::snprintf(buf, sizeof(buf), "%s: Streaming Appearance Look #%d / %d...",
                                              who_name(who), pick + 1, total_looks);
                            }
                            Logger::write("player: change_appearance -> %s", buf);
                            res = {true, buf};
                            return;
                        }
                    }
                }
            }
        }

        // Tier 2 Fallback: cycle across ALL populated story + wardrobe + saved outfit slots (all 31 slots)
        if (who >= 0) {
            auto all_slots = read_all_populated_outfits(ch);
            if (!all_slots.empty()) {
                std::vector<uint32_t> hashes;
                hashes.reserve(all_slots.size());
                for (const auto& s : all_slots) hashes.push_back(s.slot_hash);
                uint32_t active_slot = get_active_outfit_slot(ch);
                std::mt19937_64 rng(GetTickCount64() ^ (++g_outfit_rng_counter * 0x9E3779B97F4A7C15ULL));
                uint32_t chosen_hash = pick_random_saved_slot(hashes, active_slot, g_last_picked_appear_slot, rng());
                const PopulatedSavedSlot* chosen = nullptr;
                for (const auto& s : all_slots) if (s.slot_hash == chosen_hash) { chosen = &s; break; }
                if (chosen) {
                    bool ok = seh::run_guarded([&] {
                        reinterpret_cast<EquipSavedOutfitFn>(g_base + kEquipSavedOutfitRva)(ch, chosen->slot_hash, 0u, 0u);
                        reinterpret_cast<SetActiveOutfitSlotFn>(g_base + kSetActiveOutfitSlotRva)(ch, chosen->slot_hash, 0u, 1u);
                        reinterpret_cast<SetOutfitDirtyFlagFn>(g_base + kSetOutfitDirtyFlagRva)(ch, 0u);
                    });
                    if (ok) {
                        g_last_picked_appear_slot = chosen->slot_hash;
                        char buf[128];
                        std::snprintf(buf, sizeof(buf), "%s: Changed Appearance -> Outfit #%d / %zu (%u items)",
                                      who_name(who), chosen->display_index, all_slots.size(), chosen->garment_count);
                        Logger::write("player: change_appearance (slot fallback) -> %s", buf);
                        res = {true, buf};
                        return;
                    }
                }
            }
        }
        res = {false, "No alternate appearances found — use Open Wardrobe Anywhere to customize"};
    }, 450);
    return res;
}

PlayerResult open_wardrobe_anywhere() {
    if (!g_bound) return {false, "Player module not bound"};
    if (g_wardrobe_vm_uncertain) {
        return {false, "Wardrobe Anywhere disabled after VM fault — restart game to retry"};
    }
    PlayerResult res{false, "Game world not active — unpause first"};
    dispatch::run_sync([&] {
        uintptr_t ped = get_local_ped();
        if (!ped) { res = {false, "No active player character"}; return; }
        if (is_screen_fading_or_out() || is_ped_dead_or_dying(ped) || is_player_in_vehicle() || is_mission_flag_on()) {
            res = {false, "Wardrobe & Trunk Anywhere works on foot in free roam"};
            return;
        }
        uint32_t ch = get_active_char_hash();
        if (ch != kJasonHash && ch != kLuciaHash) {
            res = {false, "Play as Jason or Lucia on foot in free roam"};
            return;
        }
        ScriptEntity me = get_player_script_entity();
        if (!me.valid()) { res = {false, "Player entity unavailable"}; return; }

        nat::NativeArgs pc; pc.push_u32(ch);
        ScriptEntity pers = nat::invoke_entity(g_base, kNatGetPersCharRva, pc);
        ScriptEntity story_ped{};
        if (pers.valid()) {
            nat::NativeArgs pp; pp.push_entity(pers);
            story_ped = nat::invoke_entity(g_base, kNatGetPersCharPedRva, pp);
        }
        if (!story_ped.valid() || story_ped.a != me.a || story_ped.b != me.b) {
            res = {false, "Story character is not ready right now"};
            return;
        }

        const auto script = find_story_script();
        if (!script.shared) { res = {false, "Story wardrobe script is not ready"}; return; }

        auto search = find_wardrobe_controller(g_base, script);
        uintptr_t controller = search.controller;
        if (!controller) { res = {false, "Wardrobe controller not ready in story heap"}; return; }
        if (vm_read<uintptr_t>(controller + 0x68) || vm_read<uintptr_t>(controller + 0x130)) {
            res = {false, "A wardrobe session is already open"};
            return;
        }

        nat::NativeArgs ca; ca.push_entity(me); ca.push_bool(true);
        NatVec3 pos = nat::invoke_vec3(g_base, kNatGetEntityCoordsRva, ca);
        nat::NativeArgs ha; ha.push_entity(me);
        float hdg = nat::invoke_f32(g_base, kNatGetEntityHeadingRva, ha, 0.0f);
        if (!std::isfinite(pos.x) || !std::isfinite(pos.y) || !std::isfinite(pos.z) || !std::isfinite(hdg)) {
            res = {false, "Player position unavailable"};
            return;
        }

        constexpr uintptr_t kProviderOff = 0x128;
        constexpr uint32_t kPrepareProvider = 0x65CCB5u;
        constexpr uint32_t kStartWardrobe   = 0x167C57u;

        if (!vm_read<uintptr_t>(controller + kProviderOff)) {
            if (!search.story_owned) { res = {false, "Wardrobe controller not owned by story"}; return; }
            VmFuncRef prep{kPrepareProvider, 0, script.shared};
            const uint64_t pargs[2] = {controller, 1};
            uint64_t ready = 0;
            if (!call_story_vm_func(g_base + kScriptCallRva, script, &prep, 2, pargs, 1, &ready) || !ready) {
                res = {false, "Failed to initialize wardrobe provider"};
                return;
            }
            auto refreshed = find_wardrobe_controller(g_base, script);
            if (!refreshed.story_owned || !vm_read<uintptr_t>(refreshed.controller + kProviderOff)) {
                res = {false, "Wardrobe provider not ready after init"};
                return;
            }
            controller = refreshed.controller;
        }

        const std::array<float, 5> loc{pos.x, pos.y, pos.z, pos.x, hdg};
        std::array<uint32_t, 12> payload{0, 0, 0, 0, 0, 0x52u, ch, 0xA5B6815Eu,
                                         0x2E2FE61Du, 0x402D9168u, 0xBEB3B646u, 0};
        std::memcpy(payload.data(), loc.data(), sizeof(loc));
        uint64_t args[9]{controller, 2};
        std::memcpy(args + 2, payload.data(), sizeof(payload));
        uint64_t result = 0;
        VmFuncRef start_fn{kStartWardrobe, 0, script.shared};
        if (!call_story_vm_func(g_base + kScriptCallRva, script, &start_fn, 9, args, 1, &result)) {
            res = {false, "Wardrobe script call failed — restart game before retrying"};
            return;
        }
        Logger::write("player: open_wardrobe_anywhere launched cleanly");
        res = {true, "Opened Wardrobe & Trunk Storage!"};
    }, 600);
    return res;
}

} // namespace mm::player
