#pragma once

/**
 * @file DetailPageWindow.h
 *
 * @brief A detail page (an Anton extension, pages.showDetail) shown as a
 *        framed panel over the dimmed current page, as the unit's own
 *        detail windows (DetailFader, DetailEnvelope) are drawn: the panel
 *        black with a dark grey frame, the rest of the screen dimmed.
 *
 * The panel holds the detail page's controls and groups at their own
 * bounds (Preset::getDetailBounds frames them with a margin); a touch on
 * them is theirs, a touch outside the panel closes the detail. The knobs:
 * the page's controls of its control set (Preset::getDetailControlSetId)
 * take them while the window is the active one (the PotBroadcaster hands a
 * turn to the active window's components only); the page below gets them
 * back when it closes.
 */

#include "ParameterMapWindow.h"
#include "ControlComponent.h"
#include "GroupControl.h"
#include "MainDelegate.h"
#include "Preset.h"

#include <vector>

class DetailPagePanel : public Component
{
public:
    DetailPagePanel(Preset &newPreset, uint8_t newPageId, MainDelegate &newDelegate)
        : preset(newPreset), pageId(newPageId), delegate(newDelegate)
    {
        setName("DetailPagePanel");
        panel = preset.getDetailBounds(pageId);
        controlSetId = preset.getDetailControlSetId(pageId);

        for (const auto &[id, group] : preset.groups) {
            (void)id;
            if (group.isValid() && (group.getPageId() == pageId)) {
                if (GroupControl *g = new GroupControl(group)) {
                    addChildComponent(g);
                    delegate.assignComponentToGroup(group.getId(), g);
                }
            }
        }
        for (const Control &control : preset.controls) {
            if (control.getPageId() != pageId) {
                continue;
            }
            ControlComponent *cc = ControlComponent::createControlComponent(control, delegate);
            if (!cc) {
                continue;
            }
            addChildComponent(cc);
            delegate.assignComponentToControl(control.getId(), cc);
            cc->releasePot();
            if (control.isVisible() && (control.getControlSetId() == controlSetId)
                && !control.inputs.empty() && !control.values.empty()) {
                cc->assignPot(control.inputs[0].getPotId(), control.values[0].getPotSteps());
            }
            components.push_back(cc);
        }
    }

    virtual ~DetailPagePanel()
    {
        detach();
    }

    /* the controls and groups given back to the preset (their components no
     * longer answer for them), the knobs released: done when the detail
     * closes, before the window is deleted, which may be later (and the
     * preset gone by then) */
    void detach(void)
    {
        if (detached) {
            return;
        }
        detached = true;
        for (const Control &control : preset.controls) {
            if (control.getPageId() != pageId) {
                continue;
            }
            for (ControlComponent *cc : components) {
                if (control.getComponent() == cc) {
                    cc->releasePot();
                    delegate.removeComponentFromControl(control.getId());
                    break;
                }
            }
        }
        for (ControlComponent *cc : components) {
            cc->releasePot();
        }
        for (const auto &[id, group] : preset.groups) {
            (void)id;
            if (group.isValid() && (group.getPageId() == pageId)) {
                delegate.removeComponentFromGroup(group.getId());
            }
        }
    }

    uint8_t getPageId(void) const
    {
        return (pageId);
    }

    void paint(Graphics &g) override
    {
        const int x = panel.getX(), y = panel.getY();
        const int w = panel.getWidth(), h = panel.getHeight();

        g.setColour(Colours565::black);
        g.fillRect(x, y, w, h);
        g.setColour(Colours565::darkgrey);
        g.drawRect(x, y, w, h);
        g.drawRect(x + 1, y + 1, w - 2, h - 2);
    }

    /* the page below dimmed, around the panel: once, by the RepaintManager,
     * over a page it has just painted (DetailPageWindow::dimWindowsBelow);
     * dimmed again in every frame, a control repainted under it would show
     * brighter than the rest until enough frames had darkened it too */
    void dimAround(Graphics &g)
    {
        const int x = panel.getX(), y = panel.getY();
        const int w = panel.getWidth(), h = panel.getHeight();
        const int width = getWidth(), height = getHeight();

        if (y > 0) {
            g.dim(0, 0, width, y, Colours565::black);
        }
        if (y + h < height) {
            g.dim(0, y + h, width, height - (y + h), Colours565::black);
        }
        if (x > 0) {
            g.dim(0, y, x, h, Colours565::black);
        }
        if (x + w < width) {
            g.dim(x + w, y, width - (x + w), h, Colours565::black);
        }
    }

    void resized(void) override
    {
    }

    /* a touch outside the panel closes the detail (on the panel's own
     * ground it does nothing) */
    void onTouchDown(const TouchEvent &touchEvent) override
    {
        /* in the panel's own coordinates (the event may be a child's, on
         * its way up) */
        const int x = (int)touchEvent.getScreenX() - (int)getScreenX();
        const int y = (int)touchEvent.getScreenY() - (int)getScreenY();
        if ((x < panel.getX()) || (y < panel.getY())
            || (x >= panel.getX() + panel.getWidth())
            || (y >= panel.getY() + panel.getHeight())) {
            delegate.closeDetailPage();
        }
    }

private:
    Preset &preset;
    uint8_t pageId;
    MainDelegate &delegate;
    Rectangle panel;
    uint8_t controlSetId = 0;
    std::vector<ControlComponent *> components;
    bool detached = false;
};

class DetailPageWindow : public ParameterMapWindow
{
public:
    DetailPageWindow(Preset &preset, uint8_t pageId, MainDelegate &newDelegate)
        : delegate(newDelegate)
    {
        setName("DetailPageWindow");
        content = new DetailPagePanel(preset, pageId, delegate);
        setOwnedContent(content);
        setBounds(0, 25, 1024, 575);
        setVisible(true);
    }

    virtual ~DetailPageWindow() = default;

    void resized(void) override
    {
        content->setBounds(0, 0, getWidth(), getHeight());
    }

    uint8_t getPageId(void) const
    {
        return (content->getPageId());
    }

    void onTouchOutside(void) override
    {
        delegate.closeDetailPage();
    }

    bool dimsWindowsBelow(void) const override
    {
        return (true);
    }

    void dimWindowsBelow(Graphics &g) override
    {
        content->dimAround(g);
    }

    /* closed: nothing of the preset's is held any longer, the window leaves
     * the window manager and the parameter map (deleted later) */
    void retire(void)
    {
        content->detach();
        System::windowManager.removeWindow(this);
        foregroundMap().removeWindow(this);
    }

    /* the page selection's button (the right lower one) closes the detail,
     * as it closes the unit's detail windows; the others do nothing here */
    void onButtonDown(uint8_t buttonId) override
    {
        if (buttonId == 5) {
            delegate.closeDetailPage();
        }
    }

private:
    MainDelegate &delegate;
    DetailPagePanel *content = nullptr;
};
