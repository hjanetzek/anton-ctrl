/*
* Electra One MIDI Controller Firmware
* See COPYRIGHT file at the top of the source tree.
*
* This product includes software developed by the
* Electra One Project (http://electra.one/).
*
* This program is free software: you can redistribute it and/or modify
* it under the terms of the GNU General Public License as published by
* the Free Software Foundation, either version 3 of the License, or
* (at your option) any later version.
*
* This program is distributed in the hope that it will be useful,
* but WITHOUT ANY WARRANTY; without even the implied warranty of
* MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
* GNU General Public License for more details.
*
* You should have received a copy of the GNU General Public License
* along with this program.
*/

#include "luaPage.h"
#include "Preset.h"
#include "MainDelegate.h"
#include "luaPreset.h"
#include "SurfaceOrigin.h"
#include "luaPaint.h"


static Page *getPage(lua_State *L, uint8_t stackPosition)
{
    return (
        *reinterpret_cast<Page **>(luaL_checkudata(L, stackPosition, "Page")));
}

int luaopen_pages(lua_State *L)
{
    luaL_newlib(L, pages_functions);
    return 1;
}

int pages_get(lua_State *L)
{
    lua_settop(L, 1);
    int pageId = luaLE_checkPageId(L, 1);

    const Page &page = ctx(L).preset->getPage(pageId);

    /* As the mk2: a page in range that the preset does not declare is a
     * stand-in whose id is 0 and whose name is empty, not an error.
     * preset.getPage() is the one that answers nil. */
    luaLE_pushObject(L, "Page", page.isValid() ? &page : &Preset::pageNotFound);
    return (1);
}

/**
 * @brief pages.getAll()
 *
 * Every page of the preset, in order, as an array a script can walk. The page
 * ids are fixed and known, so this saves nothing but the loop - which is the
 * point: a script that wants to rename or hide a run of pages should not have
 * to know how many there are.
 */
int pages_getAll(lua_State *L)
{
    lua_settop(L, 0);
    lua_newtable(L);

    int index = 1;

    /* Walked over the preset's own map rather than over page ids 1 to twelve:
     * getPage() logs a missing page as an error, and a preset with four pages
     * would have filled the log with eight of them every time a script asked. */
    for (const auto &[pageId, page] : ctx(L).preset->pages) {
        (void)pageId;

        if (page.isValid()) {
            luaLE_pushArrayObject(L, index, "Page", &page);
            index++;
        }
    }

    return (1);
}

int pages_getActive(lua_State *L)
{
    lua_settop(L, 0);

    int pageId = ctx(L).delegate->getCurrentPageId();
    const Page &page = ctx(L).preset->getPage(pageId);

    if (page.isValid()) {
        luaLE_pushObject(L, "Page", &page);
        return (1);
    }
    return (luaL_error(L, "failed: page %d does not exist", pageId));
}

int pages_display(lua_State *L)
{
    LUA_PAINT_PURITY(L, "pages.display");
    int numParameters = lua_gettop(L);
    int pageId = 1;
    int controlSetId = 0;

    if (numParameters > 0) {
        pageId = luaLE_checkPageId(L, 1);
    }

    if (numParameters > 1) {
        /* From one in a script, from zero below it. */
        controlSetId = luaLE_checkControlSetId(L, 2) - 1;
    }

    /* the row and selection reset it causes are Lua's (surface contract) */
    SurfaceOrigin::Scope origin(SurfaceOrigin::lua);
    ctx(L).delegate->switchPage(pageId, controlSetId);
    return (0);
}

int pages_setActiveControlSet(lua_State *L)
{
    LUA_PAINT_PURITY(L, "pages.setActiveControlSet");
    lua_settop(L, 1);
    int controlSetId = luaLE_checkControlSetId(L, 1);
    controlSetId--;
    SurfaceOrigin::Scope origin(SurfaceOrigin::lua);
    ctx(L).delegate->switchControlSet(controlSetId);
    return (0);
}

int pages_getActiveControlSet(lua_State *L)
{
    lua_settop(L, 0);
    lua_pushinteger(L, ctx(L).delegate->getCurrentControlSetId() + 1);

    return (1);
}

/**
 * @brief pages.setControlSetIndicatorVisible(shouldBeVisible)
 *
 * Whether the page shows which control set is active: the bars at its sides, or
 * the highlight behind the active row, whichever the controller is set to. For
 * a preset that draws its own. Dimming the other sets is left alone, since that
 * is how they are told apart from the active one rather than a mark beside it.
 */
int pages_setControlSetIndicatorVisible(lua_State *L)
{
    LUA_PAINT_PURITY(L, "pages.setControlSetIndicatorVisible");
    lua_settop(L, 1);
    ctx(L).preset->setControlSetIndicatorVisible(lua_toboolean(L, 1));
    ctx(L).delegate->refreshControlSetIndicator();
    return (0);
}

int pages_isControlSetIndicatorVisible(lua_State *L)
{
    lua_settop(L, 0);
    lua_pushboolean(L, ctx(L).preset->isControlSetIndicatorVisible());
    return (1);
}

/**
 * @brief pages.showDetail(pageId) (an Anton extension)
 *
 * A detail page (the preset file's page field "detail": true) shown as a
 * framed panel over the dimmed current page, as the unit's detail windows;
 * the one shown before closes. Its controls take the touches on the panel
 * and the knobs; a touch outside the panel, a page switch, a load or a
 * state restore closes it. In the background the preset keeps it and shows
 * it when it comes forward. Returns true, or false when the page is no
 * detail page or is the current page.
 */
int pages_showDetail(lua_State *L)
{
    LUA_PAINT_PURITY(L, "pages.showDetail");
    lua_settop(L, 1);
    const int pageId = luaLE_checkPageId(L, 1);
    lua_pushboolean(L, ctx(L).delegate->showDetailPage(pageId));
    return (1);
}

/** @brief pages.closeDetail(): the detail page closed; true when one was shown. */
int pages_closeDetail(lua_State *L)
{
    LUA_PAINT_PURITY(L, "pages.closeDetail");
    lua_settop(L, 0);
    lua_pushboolean(L, ctx(L).delegate->closeDetailPage());
    return (1);
}

/** @brief pages.getDetail(): the detail page shown (a Page), or nil. */
int pages_getDetail(lua_State *L)
{
    lua_settop(L, 0);
    const uint8_t pageId = ctx(L).preset->getDetailPageId();
    if (!pageId) {
        lua_pushnil(L);
        return (1);
    }
    const Page &page = ctx(L).preset->getPage(pageId);
    if (!page.isValid()) {
        lua_pushnil(L);
        return (1);
    }
    luaLE_pushObject(L, "Page", &page);
    return (1);
}

/** @brief page:isDetail(): whether the page is a detail page. */
int page_isDetail(lua_State *L)
{
    lua_settop(L, 1);
    if (Page *page = getPage(L, 1)) {
        lua_pushboolean(L, page->isDetail());
        return (1);
    }
    return (luaL_error(L, "failed: not a valid page"));
}

int page_delete(lua_State *L)
{
    lua_settop(L, 1);
    return (0);
}

int page_getId(lua_State *L)
{
    lua_settop(L, 1);
    int id = 0;

    if (Page *page = getPage(L, 1)) {
        id = page->getId();
        lua_pushinteger(L, id);
        return (1);
    }
    return (luaL_error(L, "failed: not a valid page"));
}

int page_setName(lua_State *L)
{
    LUA_PAINT_PURITY(L, "page:setName");
    lua_settop(L, 2);

    Page *page = getPage(L, 1);
    const char *name = luaL_checkstring(L, 2);

    if (page) {
        ctx(L).delegate->setPageName(page->getId(), name);
    } else {
        return (luaL_error(L, "failed: not a valid page"));
    }
    return (0);
}

int page_getName(lua_State *L)
{
    lua_settop(L, 1);

    if (Page *page = getPage(L, 1)) {
        lua_pushstring(L, page->getName());
        return (1);
    }
    return (luaL_error(L, "failed: not a valid page"));
}

/**
 * @brief page:setHidden(shouldBeHidden)
 *
 * A hidden page is left out of the page selection screen. Nothing on the
 * current page changes, and the selection screen reads the flag when it is
 * opened, so there is nothing to repaint here.
 */
int page_setHidden(lua_State *L)
{
    LUA_PAINT_PURITY(L, "page:setHidden");
    lua_settop(L, 2);

    Page *page = getPage(L, 1);
    bool shouldBeHidden = luaLE_checkBoolean(L, 2);

    if (page) {
        if (page->isHidden() != shouldBeHidden) {
            page->setHidden(shouldBeHidden);
            /* the page list of 02 52 has every page's flag (7E 62) */
            ctx(L).delegate->pageViewChanged();
        }
    } else {
        return (luaL_error(L, "failed: not a valid page"));
    }
    return (0);
}

int page_isHidden(lua_State *L)
{
    lua_settop(L, 1);

    if (Page *page = getPage(L, 1)) {
        lua_pushboolean(L, page->isHidden());
        return (1);
    }
    return (luaL_error(L, "failed: not a valid page"));
}

/**
 * @brief page:lockActiveControlSet(shouldBeLocked)
 *
 * Holds the page on the control set it is showing: the control set buttons do
 * not move it, pages.setActiveControlSet() does not, and paging away and back
 * lands on it. Anything false or nil unlocks.
 *
 * A preset that has not been entered yet is showing nothing - onLoad runs
 * before the first page is drawn, and the current control set is still the
 * last preset's - so there the set held is the one the page opens on.
 */
int page_lockActiveControlSet(lua_State *L)
{
    LUA_PAINT_PURITY(L, "page:lockActiveControlSet");
    lua_settop(L, 2);

    Page *page = getPage(L, 1);

    if (!page) {
        return (luaL_error(L, "failed: not a valid page"));
    }

    if (!lua_toboolean(L, 2)) {
        page->unlockControlSet();
    } else if (!page->isControlSetLocked()) {
        page->lockControlSet(preset_isEntered(ctx(L))
                                 ? ctx(L).delegate->getControlSetForPage(page->getId())
                                 : page->getDefaultControlSetId());
    }

    return (0);
}

/** @brief page:isActiveControlSetLocked() */
int page_isActiveControlSetLocked(lua_State *L)
{
    lua_settop(L, 1);

    if (Page *page = getPage(L, 1)) {
        lua_pushboolean(L, page->isControlSetLocked());
        return (1);
    }
    return (luaL_error(L, "failed: not a valid page"));
}

int page_print(lua_State *L)
{
    lua_settop(L, 1);

    if (Page *page = getPage(L, 1)) {
        page->print(LOG_LUA);
    }

    return (0);
}

void page_register(lua_State *L)
{
    lua_register(L, "Page", pages_get);
    luaL_newmetatable(L, "Page");

    lua_pushcfunction(L, page_delete);
    lua_setfield(L, -2, "__gc");

    lua_pushvalue(L, -1);
    lua_setfield(L, -2, "__index");

    luaLE_addObjectMethods(L, page_functions);

    lua_pop(L, 1);
}

void pages_onChange(lua_State *L, uint8_t newPageId, uint8_t oldPageId)
{
    LuaStackGuard guard(L);

    const char *function = "onChange";
    luaLE_pushModuleFunction(L, "pages", function);

    if (lua_isfunction(L, -1)) {
        lua_pushnumber(L, newPageId);
        lua_pushnumber(L, oldPageId);
        if (lua_pcall(L, 2, 0, 0) != 0) {
            System::logger.write(LOG_LUA,
                                 "error running function '%s': %s",
                                 function,
                                 lua_tostring(L, -1));
        }
    }
    luaLE_postFunctionCleanUp(L);
}

/* pages.onDetailChange(new, old) (an Anton extension): the detail page shown
 * over the current page changed, 0 for none: shown (new, 0), replaced (new,
 * old), closed (0, old) - by the script itself, a touch outside the panel,
 * a page switch or the host (anton_detail_close). Not called for a load,
 * a reload or a state restore (the script starts without one). */
void pages_onDetailChange(lua_State *L, uint8_t newPageId, uint8_t oldPageId)
{
    LuaStackGuard guard(L);

    const char *function = "onDetailChange";
    luaLE_pushModuleFunction(L, "pages", function);

    if (lua_isfunction(L, -1)) {
        lua_pushnumber(L, newPageId);
        lua_pushnumber(L, oldPageId);
        if (lua_pcall(L, 2, 0, 0) != 0) {
            System::logger.write(LOG_LUA,
                                 "error running function '%s': %s",
                                 function,
                                 lua_tostring(L, -1));
        }
    }
    luaLE_postFunctionCleanUp(L);
}
