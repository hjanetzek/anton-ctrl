#pragma once

#include "Preset.h"
#include "PresetSlot.h"
#include "Hardware.h"
#include "LocalFile.h"

class Presets
{
public:
    Presets(const char *newAppSandbox,
            const bool &shouldKeepPresetState,
            const bool &shouldLoadPresetStateOnStartup);
    virtual ~Presets() = default;

    void assignPresetNames(void);
    void sendList(uint8_t port);

    /**
     * @brief One slot's record: what is in it, and whether it has a script.
     *
     * The file digests the newer firmware puts in this reply are left out.
     * Nothing on this model computes an MD5, and digests that were made up
     * would be worse than none: a host comparing them would upload for ever.
     */
    void sendSlotInfo(uint8_t port, uint8_t bankNumber, uint8_t slot);

    bool loadPresetById(uint8_t presetId);
    void runUploadedLuaScript(void);
    bool loadPreset(LocalFile file);
    void removePreset(uint16_t slotId);
    void reset(void);
    void runPresetLuaScript(void);

    void setBankNumberAndSlot(uint8_t presetId);
    void setBankNumberAndSlot(uint8_t newBankNumber, uint8_t newSlot);
    void setPendingBankNumberAndSlot(uint8_t newBankNumber, uint8_t newSlot);
    uint8_t getPresetId(void) const;
    void setCurrentSlot(uint8_t newSlot);
    uint8_t getCurrentSlot(void) const;
    uint8_t getPendingSlot(void) const;
    uint8_t getPendingBankNumber(void) const;
    bool isPresetChangePending(void) const;
    void setCurrentBankNumber(uint8_t newBankNumber);
    uint8_t getCurrentBankNumber(void) const;
    const char *getPresetName(uint8_t slotId) const;
    bool updateSlot(uint8_t presetId, const char *newPresetPath);

    static uint8_t convertToPresetId(uint8_t bankNumber, uint8_t slot);

    /* the context of the preset loaded (the foreground's; made anew at
     * every load), and its preset */
    PresetContext *context;
    Preset *preset;

    /* pinned presets (docs/per-preset-contexts.md 7.3) */
    bool pin(uint8_t presetId);
    bool unpin(uint8_t presetId);
    /* the slot's preset file was replaced or removed (an upload, a staged
     * commit, 05 01): its pin ends (UG p73); one in the background ends */
    void slotReplaced(uint8_t presetId);
    /* the slot's performance file was written or removed: read again by
     * the preset in memory from that slot (and the page rebuilt) */
    void reloadPerformance(uint8_t presetId);
    /* a context's performance read from its slot's file, its dataPipe
     * references listening to their pipes */
    void loadPerformance(PresetContext &c, uint8_t presetId);
    /* the mk2's lifecycle (docs/pinning-performance-plan.md P2): a preset
     * left, not pinned, is suspended - its sounding notes and clock
     * stopped, its Lua state kept - and resumed when shown again */
    void suspend(PresetContext &c);
    void resume(PresetContext &c);
    /* a context ended for good: onExit, teardown, freed */
    void end(PresetContext &c);
    /* suspended ones beyond maxSuspended, and while the contexts are at
     * MaxContexts, ended, the least recently shown first */
    void evictSuspended(void);
    /* the last switch brought a pinned preset forward (no load) */
    bool wasResumed(void) const
    {
        return (resumed);
    }
    /* presets in memory at most, the one on screen among them */
    static constexpr uint8_t MaxContexts = 16;
    /* the order presets were shown in (PresetContext::lastShown) */
    uint32_t shownCounter = 0;

    static constexpr uint8_t NumPresetsInBank = 12;
    static constexpr uint8_t NumBanks = 6;
    static constexpr uint16_t NumSlots = NumBanks * NumPresetsInBank;

private:
    void setDefaultFiles(uint8_t newBankNumber, uint8_t newSlot);
    bool resumed = false;
    void renewContext(void);
    void leaveForeground(PresetContext &c);
    bool parseInto(PresetContext &c, const char *presetFile, uint8_t presetId);
    void teardown(PresetContext &c, bool leave);
    void runLuaIn(PresetContext &c, const char *luaFile);

    const char *appSandbox;

    uint8_t currentBankNumber;
    uint8_t currentSlot;
    uint8_t pendingBankNumber;
    uint8_t pendingSlot;
    bool presetChangePending;
    PresetSlot presetSlot[NumSlots];

    bool readyForPresetSwitch;
    const bool &keepPresetState;
    const bool &loadPresetStateOnStartup;
};
