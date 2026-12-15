#include "luaControl.h"
#include "luaValue.h"
#include "luaCallbacks.h"
#include "Preset.h"
#include "MainDelegate.h"
#include "luaPaint.h"

#ifdef ANTON_HOST
/* host/bsp/hostwidgets.cpp: a script asked for the control's repaint (slot
 * 1-72, the context's tag) */
void hostControlRepaint(int slot, uint16_t controlId);
#endif


static Control *getControl(lua_State *L, uint8_t stackPosition)
{
    return (*reinterpret_cast<Control **>(
        luaL_checkudata(L, stackPosition, "Control")));
}

int luaopen_controls(lua_State *L)
{
    luaL_newlib(L, controls_functions);
    return 1;
}

/**
 * @brief The Lua object for a Control, the same one every time.
 *
 * The object is cached so that a script can hang its own fields off a control
 * - a cube's vertices, its rotation - and find them again on the next
 * callback, and so that two lookups of one control compare equal. Without the
 * cache every controls.get() would answer a fresh userdata, and the fields set
 * on the last one would be gone.
 */
void luaLE_pushControlInstance(lua_State *L, const Control &control)
{
    ControlCallbacks &entry = controlCallbacks(L, control);

    if (entry.userdata != ControlCallbacks::none) {
        lua_rawgeti(L, LUA_REGISTRYINDEX, entry.userdata);

        if (void *cached = luaL_testudata(L, -1, "Control")) {
            if (*reinterpret_cast<const Control **>(cached) == &control) {
                return;
            }
        }

        /* A stale entry: the preset was replaced and the id reused. */
        lua_pop(L, 1);
        luaL_unref(L, LUA_REGISTRYINDEX, entry.userdata);
        entry.userdata = ControlCallbacks::none;
    }

    /* No table for its fields yet: control_newindex() makes one when the
     * script first sets a field, and most controls a script names never get
     * one - a painter and a knob handler hung off each is the usual use. */
    luaLE_pushObject(L, "Control", &control);

    const int ref = luaL_ref(L, LUA_REGISTRYINDEX);

    if ((ref <= 0) || (ref > UINT16_MAX)) {
        luaL_unref(L, LUA_REGISTRYINDEX, ref);
        luaL_error(L, "too many control objects");
        return;
    }

    /* Found again rather than kept: pushing the object can register its
     * type, and an entry is not promised to stay where it was across code
     * that runs Lua. */
    controlCallbacks(L, control).userdata = (uint16_t)ref;
    lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
}

/**
 * @brief controls.print()
 *
 * Every control of the preset, to the log. What it is for is finding out what a
 * preset actually contains - the ids a script has to name, and the values each
 * control carries - without reading the preset file.
 */
int controls_print(lua_State *L)
{
    lua_settop(L, 0);

    for (const auto &control : ctx(L).preset->controls) {
        control.print(LOG_LUA);
    }

    return (0);
}

int control_create(lua_State *L)
{
    lua_settop(L, 1);
    int controlId = luaLE_checkControlId(L, 1);

    const Control &control = ctx(L).preset->getControl(controlId);

    if (control.isValid()) {
        luaLE_pushControlInstance(L, control);
        return (1);
    }
    return (luaL_error(L, "failed: control %d does not exist", controlId));
}

/*
 * A control answers its own methods, the fields a script has set on it, and
 * anything put on the shared metatable - in that order, so a script's own
 * field never hides a method it did not mean to.
 */
int control_index(lua_State *L)
{
    /* The instance's own fields, where it has been given any */
    if (lua_getuservalue(L, 1) == LUA_TTABLE) {
        lua_pushvalue(L, 2);
        lua_gettable(L, -2);

        if (!lua_isnil(L, -1)) {
            return (1);
        }
        lua_pop(L, 1);
    }
    lua_pop(L, 1);

    /* The methods */
    lua_getmetatable(L, 1);
    lua_pushvalue(L, 2);
    lua_rawget(L, -2);

    return (1);
}

int control_newindex(lua_State *L)
{
    luaL_checkudata(L, 1, "Control");

    /* The first field set on a control makes the table it is kept in. */
    if (lua_getuservalue(L, 1) != LUA_TTABLE) {
        lua_pop(L, 1);
        lua_newtable(L);
        lua_pushvalue(L, -1);
        lua_setuservalue(L, 1);
    }

    lua_pushvalue(L, 2);
    lua_pushvalue(L, 3);
    lua_settable(L, -3);

    return (0);
}

int control_repaint(lua_State *L)
{
    lua_settop(L, 1);

    if (Control *control = getControl(L, 1)) {
        /* a paint asking for its own repaint is harmless (the repaint
         * manager keeps one request; the host's widgets re-record it once);
         * another control's repaint from a paint is a side effect: it can
         * make two paints wake each other for ever, and a widget that is not
         * watched in the host is never re-recorded (luaPaint.h) */
        if (luaPaint.running
            && !((control->getId() == luaPaint.controlId)
                 && (contextTag(ctx(L)) == luaPaint.slot))
            && !luaPaintImpureCall(L, "control:repaint")) {
            return (0);
        }
        if (Component *component = control->getComponent()) {
            component->repaint();
        }
#ifdef ANTON_HOST
        /* the host's widgets: a control of any context, with or without a
         * component (host/bsp/hostwidgets.cpp) */
        hostControlRepaint(contextTag(ctx(L)), control->getId());
#endif
        return (0);
    }
    return (luaL_error(L, "failed: not a valid control"));
}

/*
 * A function kept until the control is given another, or the preset goes
 * away. Controls given the same function share one copy of it - see
 * retainCallbackFunction().
 */
static int setControlCallback(lua_State *L,
                              uint16_t ControlCallbacks::*which)
{
    if (Control *control = getControl(L, 1)) {
        luaL_checktype(L, 2, LUA_TFUNCTION);

        lua_pushvalue(L, 2);

        const uint16_t slot = retainCallbackFunction(L);
        ControlCallbacks &entry = controlCallbacks(L, *control);
        const uint16_t previous = entry.*which;

        entry.*which = slot;
        releaseCallbackFunction(L, previous);
        return (0);
    }
    return (luaL_error(L, "failed: not a valid control"));
}

int control_setPaintCallback(lua_State *L)
{
    LUA_PAINT_PURITY(L, "control:setPaintCallback");
    return (setControlCallback(L, &ControlCallbacks::paint));
}

int control_setTouchCallback(lua_State *L)
{
    LUA_PAINT_PURITY(L, "control:setTouchCallback");
    return (setControlCallback(L, &ControlCallbacks::touch));
}

int control_setPotCallback(lua_State *L)
{
    LUA_PAINT_PURITY(L, "control:setPotCallback");
    return (setControlCallback(L, &ControlCallbacks::pot));
}

int control_setPotTouchCallback(lua_State *L)
{
    LUA_PAINT_PURITY(L, "control:setPotTouchCallback");
    return (setControlCallback(L, &ControlCallbacks::potTouch));
}

int control_setSwitchCallback(lua_State *L)
{
    LUA_PAINT_PURITY(L, "control:setSwitchCallback");
    return (setControlCallback(L, &ControlCallbacks::switchPress));
}

int control_delete(lua_State *L)
{
    lua_settop(L, 1);
    return (0);
}

int control_getId(lua_State *L)
{
    int id = 0;
    lua_settop(L, 1);

    if (Control *control = getControl(L, 1)) {
        id = control->getId();
        lua_pushinteger(L, id);
        return (1);
    }
    return (luaL_error(L, "failed: not a valid control"));
}

int control_setVisible(lua_State *L)
{
    LUA_PAINT_PURITY(L, "control:setVisible");
    lua_settop(L, 2);
    Control *control = getControl(L, 1);
    bool shouldBeVisible = luaLE_checkBoolean(L, 2);

    if (control) {
        ctx(L).delegate->setControlVisible(control->getId(), shouldBeVisible);
    } else {
        return (luaL_error(L, "failed: not a valid control"));
    }
    return (0);
}

int control_isVisible(lua_State *L)
{
    lua_settop(L, 1);
    bool state = false;

    if (Control *control = getControl(L, 1)) {
        state = control->isVisible();
        lua_pushboolean(L, state);
        return (1);
    }
    return (luaL_error(L, "failed: not a valid control"));
}

int control_setName(lua_State *L)
{
    LUA_PAINT_PURITY(L, "control:setName");
    lua_settop(L, 2);
    Control *control = getControl(L, 1);
    const char *name = luaL_checkstring(L, 2);

    if (control) {
        ctx(L).delegate->setControlName(control->getId(), name);
    } else {
        return (luaL_error(L, "failed: not a valid control"));
    }
    return (0);
}

int control_getName(lua_State *L)
{
    lua_settop(L, 1);
    const char *name = "";

    if (Control *control = getControl(L, 1)) {
        name = control->getName();
        lua_pushstring(L, name);
        return (1);
    }
    return (luaL_error(L, "failed: not a valid control"));
}

int control_setColour(lua_State *L)
{
    LUA_PAINT_PURITY(L, "control:setColor");
    lua_settop(L, 2);
    Control *control = getControl(L, 1);
    int colour = luaL_checkinteger(L, 2);

    if (control) {
        ctx(L).delegate->setControlColour(control->getId(), colour);
    } else {
        return (luaL_error(L, "failed: not a valid control"));
    }
    return (0);
}

int control_getColour(lua_State *L)
{
    lua_settop(L, 1);
    int colour = 0;

    if (Control *control = getControl(L, 1)) {
        colour = control->getColour();
        lua_pushinteger(L, colour);
        return (1);
    }
    return (luaL_error(L, "failed: not a valid control"));
}

/**
 * @brief control:getVariant()
 *
 * The shape the control was given - a thin fader, a dial, a checkbox. The
 * numbers are the mk2's, so a script can compare against the same ones on
 * either panel.
 */
int control_getVariant(lua_State *L)
{
    lua_settop(L, 1);

    if (Control *control = getControl(L, 1)) {
        lua_pushinteger(L, (int)control->getVariant());
        return (1);
    }
    return (luaL_error(L, "failed: not a valid control"));
}

/**
 * @brief control:setVariant(variant)
 *
 * The numbers are the mk2's, gaps and all, which is why they are checked
 * against the list rather than against a range: a preset naming a variant this
 * model has not been given is told so, rather than drawing whatever the four
 * bits happened to mean.
 */
int control_setVariant(lua_State *L)
{
    LUA_PAINT_PURITY(L, "control:setVariant");
    lua_settop(L, 2);

    Control *control = getControl(L, 1);
    int variant = luaL_checkinteger(L, 2);

    switch ((Control::Variant)variant) {
        case Control::Variant::Default:
        case Control::Variant::Thin:
        case Control::Variant::ValueOnly:
        case Control::Variant::Dial:
        case Control::Variant::Checkbox:
        case Control::Variant::Baseline:
            break;
        default:
            return (luaL_error(L, "failed: unknown variant: %d", variant));
    }

    if (control) {
        ctx(L).delegate->setControlVariant(control->getId(), variant);
    } else {
        return (luaL_error(L, "failed: not a valid control"));
    }
    return (0);
}

int control_setPot(lua_State *L)
{
    LUA_PAINT_PURITY(L, "control:setPot");
    lua_settop(L, 3);

    Control *control = getControl(L, 1);
    int controlSet = luaL_checkinteger(L, 2);
    int potId = luaL_checkinteger(L, 3);

    luaL_argcheck(L,
                  1 <= controlSet && controlSet <= 3,
                  2,
                  "failed: controlSet must be between 1 and 3");

    luaL_argcheck(L,
                  1 <= potId && potId <= 12,
                  3,
                  "failed: potId must be between 1 and 12");

    if (control) {
        ctx(L).delegate->setControlPot(control->getId(), controlSet, potId);
    } else {
        return (luaL_error(L, "failed: not a valid control"));
    }
    return (0);
}

int control_setBounds(lua_State *L)
{
    LUA_PAINT_PURITY(L, "control:setBounds");
    lua_settop(L, 2);

    Control *control = getControl(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);

    lua_rawgeti(L, 2, 1);
    lua_rawgeti(L, 2, 2);
    lua_rawgeti(L, 2, 3);
    lua_rawgeti(L, 2, 4);
    int x = luaL_checkinteger(L, -4);
    int y = luaL_checkinteger(L, -3);
    int width = luaL_checkinteger(L, -2);
    int height = luaL_checkinteger(L, -1);

    if (control) {
        ctx(L).delegate->setControlBounds(control->getId(),
                                      Rectangle(x, y, width, height));
    } else {
        return (luaL_error(L, "failed: not a valid control"));
    }
    return (0);
}

int control_getBounds(lua_State *L)
{
    lua_settop(L, 1);
    Rectangle bounds;

    if (Control *control = getControl(L, 1)) {
        bounds = control->getBounds();

        lua_newtable(L);
        luaLE_pushArrayInteger(L, 1, bounds.getX());
        luaLE_pushArrayInteger(L, 2, bounds.getY());
        luaLE_pushArrayInteger(L, 3, bounds.getWidth());
        luaLE_pushArrayInteger(L, 4, bounds.getHeight());

        return (1);
    }
    return (luaL_error(L, "failed: not a valid control"));
}

int control_setSlot(lua_State *L)
{
    LUA_PAINT_PURITY(L, "control:setSlot");
    Control *control = getControl(L, 1);
    int slot = luaL_checkinteger(L, 2);

    luaL_argcheck(
        L, 1 <= slot && slot <= 36, 2, "failed: slot must be between 1 and 36");

    // Get the optional pageId parameter, or use a default value if not provided
    int pageId = lua_isnoneornil(L, 3) ? 0 : luaL_checkinteger(L, 3);

    if (control) {
        if (pageId) {
            ctx(L).delegate->setControlSlot(control->getId(), pageId, slot);
        } else {
            ctx(L).delegate->setControlSlot(control->getId(), slot);
        }
    } else {
        return (luaL_error(L, "failed: not a valid control"));
    }
    return (0);
}

/**
 * @brief control:getActiveValueId()
 *
 * The id of the value the control's knob turns now: an envelope's or a pad's
 * handle, which knob touch and the next/previous buttons choose, or the value
 * of the control's first input. The mk2's.
 */
int control_getActiveValueId(lua_State *L)
{
    lua_settop(L, 1);

    Control *control = getControl(L, 1);

    if (!control) {
        return (luaL_error(L, "failed: not a valid control"));
    }

    const char *valueId = ctx(L).delegate->getActiveValueId(control->getId());

    if (valueId) {
        lua_pushstring(L, valueId);
    } else {
        lua_pushnil(L);
    }
    return (1);
}

/**
 * @brief control:setActiveValueId(valueId)
 *
 * Makes a value the one the knob turns, as 14 56 does (docs/surface-link.md
 * 6c). True when it is the active one now: false for a control not on the
 * current page, a value it does not have, or another value of a control with
 * a single knob value.
 */
int control_setActiveValueId(lua_State *L)
{
    LUA_PAINT_PURITY(L, "control:setActiveValueId");
    lua_settop(L, 2);

    Control *control = getControl(L, 1);
    const char *valueId = luaL_checkstring(L, 2);

    if (!control) {
        return (luaL_error(L, "failed: not a valid control"));
    }
    const bool active = ctx(L).delegate->setActiveValue(control->getId(), valueId);
    if (active && controlViewHook) {
        controlViewHook(ctx(L).preset, control->getPageId(), ControlView::active);
    }
    lua_pushboolean(L, active);
    return (1);
}

int control_getValueIds(lua_State *L)
{
    lua_settop(L, 1);

    if (Control *control = getControl(L, 1)) {
        uint8_t i = 1;
        lua_newtable(L);

        for (auto &value : control->values) {
            luaLE_pushArrayString(L, i, value.translateId(value.getHandle()));
            i++;
        }
        return (1);
    }
    return (luaL_error(L, "failed: not a valid control"));
}

int control_getValue(lua_State *L)
{
    int numParameters = lua_gettop(L);
    if (numParameters > 2) {
        lua_settop(L, 2);
    }
    Control *control = getControl(L, 1);
    const char *valueId =
        (numParameters == 2) ? luaL_checkstring(L, 2) : "value";

    if (control) {
        /* nil for a value the control does not have (a control without
         * values, a Custom control's fewer): it was a pointer past them
         * (tests/fuzz) */
        const ControlValue *value = control->findValueByValueId(valueId);
        if (!value) {
            lua_pushnil(L);
            return (1);
        }
        luaLE_pushObject(L, "ControlValue", value);
        return (1);
    }
    return (luaL_error(L, "failed: not a valid control"));
}

int control_getValues(lua_State *L)
{
    lua_settop(L, 1);

    if (Control *control = getControl(L, 1)) {
        uint8_t i = 1;
        lua_newtable(L);

        for (auto &value : control->values) {
            luaLE_pushArrayObject(L, i, "ControlValue", &value);
            i++;
        }
        return (1);
    }
    return (luaL_error(L, "failed: not a valid control"));
}

int control_print(lua_State *L)
{
    lua_settop(L, 1);

    if (Control *control = getControl(L, 1)) {
        control->print(LOG_ERROR);
    }

    return (0);
}

void control_register(lua_State *L)
{
    lua_register(L, "Control", control_create);
    luaL_newmetatable(L, "Control");

    lua_pushcfunction(L, control_delete);
    lua_setfield(L, -2, "__gc");

    lua_pushcfunction(L, control_index);
    lua_setfield(L, -2, "__index");

    lua_pushcfunction(L, control_newindex);
    lua_setfield(L, -2, "__newindex");

    luaLE_addObjectMethods(L, control_functions);

    lua_pop(L, 1);
}
