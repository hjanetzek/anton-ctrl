#pragma once

#include "Window.h"
#include "ParameterMap.h"

class ParameterMapWindow : public Window
{
public:
    ParameterMapWindow()
    {
        foregroundMap().addWindow(this);
        foregroundMap().listWindows();
    }

    virtual ~ParameterMapWindow() override
    {
        foregroundMap().removeWindow(this);
        foregroundMap().listWindows();
    };
};
