// 本文件由 tools/gen_patches.py 依据 configs/gamemd_1001.json 生成，请勿手改。
#pragma once

struct RawPatchEntry { unsigned int addr; const unsigned char* expect; unsigned int expectLen;
                       const unsigned char* replace; unsigned int replaceLen; const char* name; };

static const unsigned int kGameFileSize = 4813072u;
static const unsigned int kGameCrc32 = 0x54CC0A13u;
static const unsigned int kGameTimestamp = 0x3BDF544Eu;

static const unsigned char kPatch0_expect[] = { 0x51, 0x53, 0x56, 0x68, 0x08, 0xF4, 0x81, 0x00 };
static const unsigned char kPatch0_replace[] = { 0xB0, 0x01, 0xC3 };
static const unsigned char kPatch1_expect[] = { 0x83, 0xEC, 0x1C, 0x53, 0x55, 0x56, 0x57 };
static const unsigned char kPatch1_replace[] = { 0xB0, 0x01, 0xC3 };
static const unsigned char kPatch2_expect[] = { 0x68, 0x14, 0x0F, 0x84, 0x00 };
static const unsigned char kPatch2_replace[] = { 0xE9, 0x88, 0x00, 0x00, 0x00 };

static const RawPatchEntry kRawPatches[] = {
    { 0x49F5C0, kPatch0_expect, sizeof(kPatch0_expect), kPatch0_replace, sizeof(kPatch0_replace), "CopyProtect__IsLauncherRunning" },
    { 0x49F620, kPatch1_expect, sizeof(kPatch1_expect), kPatch1_replace, sizeof(kPatch1_replace), "CopyProtect__NotifyLauncher" },
    { 0x6BBE56, kPatch2_expect, sizeof(kPatch2_expect), kPatch2_replace, sizeof(kPatch2_replace), "WinMain__SkipCreateAppMutex" },
};
static const unsigned int kRawPatchCount = 3;

static const char* kVerifyOnly[] = { "CopyProtect__Validate @ 0x49F7A0", "GetCDIndex @ 0x4A80D0" };
static const unsigned int kVerifyOnlyCount = 2;
