/**
 * @file PresetContexts.h
 *
 * @brief The preset contexts: one per preset in memory, the foreground's on
 *        screen (docs/per-preset-contexts.md).
 *
 * A context owns its preset, its parameter map and the application's
 * per-preset state (ContextState); its Lua state is made and closed by
 * Presets. A preset switch ends one context and makes another: whatever held
 * the old one's preset or map - the window, the MIDI handling, MIDI learn,
 * the value events - is rebound through onForeground.
 */
#pragma once

#include "luaContext.h"
#include "ContextState.h"

#include <functional>
#include <vector>

class PresetContexts
{
public:
    /** @brief A new context for the slot, with an empty preset and map
     *  (onCreate configures them). */
    PresetContext *create(uint8_t bank, uint8_t slot);

    /** @brief Frees the context: its preset, map and state. Its Lua state
     *  must be closed already, and it must not be the foreground. */
    void destroy(PresetContext *context);

    /** @brief The context on screen; made empty if there is none yet. */
    PresetContext &foreground(void);

    /** @brief Brings a context forward and rebinds the UI to it. */
    void setForeground(PresetContext *context);

    /** @brief Every context alive, the foreground's among them. */
    const std::vector<PresetContext *> &all(void) const
    {
        return (contexts);
    }

    /** Called for every new context: the application configures its map
     *  (the sandbox, the change hook). */
    std::function<void(PresetContext &)> onCreate;

    /** Pinning (Presets::pin, unpin), set once the application can: a
     *  0-based preset id (bank * 12 + slot). */
    std::function<bool(uint8_t)> pin;
    std::function<bool(uint8_t)> unpin;
    /** A slot's files replaced behind the firmware's back (the host's state
     *  restore): the preset names read again, and a context of that slot in
     *  the background ends (Presets::slotReplaced). */
    std::function<void(uint8_t)> replaced;

    /** How many suspended presets (left, not pinned) stay in memory; the
     *  least recently shown beyond that is evicted (onExit). 0: none, a
     *  preset left ends at once (the mk1's way). The host's
     *  --max-suspended. */
    uint8_t maxSuspended = 4;

    /** The window: the foreground's delegate. */
    MainDelegate *foregroundDelegate = nullptr;

    /** @brief The context on screen, or nullptr while there is none (not
     *  made). */
    const PresetContext *foregroundIfAny(void) const
    {
        return (foregroundContext);
    }

    /** @brief The live context of a slot (0-based), or nullptr. */
    PresetContext *find(uint8_t bank, uint8_t slot) const;

    /** Called when the foreground changes, with the new one. */
    std::function<void(PresetContext &)> onForeground;

private:
    PresetContext *foregroundContext = nullptr;
    std::vector<PresetContext *> contexts;
};

/** @brief The one set of contexts. */
PresetContexts &presetContexts(void);

/** @brief Whether the preset of a slot (0-based id, bank * 12 + slot) is
 *  pinned. */
bool isPresetPinned(uint8_t presetId);

/** @brief The preset on screen pinned, or unpinned when it is (the PIN
 *  PRESET button, the togglePinPreset command); false when refused. */
bool togglePinPreset(void);
