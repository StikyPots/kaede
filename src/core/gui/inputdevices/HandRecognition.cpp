#include "HandRecognition.h"

#include <algorithm>  // for max
#include <cstring>  // for strcmp
#include <string>   // for all...

#include "control/Control.h"                                      // for Control
#include "gui/MainWindow.h"                                       // for MainWindow
#include "gui/XournalView.h"                                      // for XournalView
#include "control/settings/Settings.h"                            // for SEl...
#include "gtk/gtk.h"                                              // for Gtk...
#include "gui/inputdevices/InputEvents.h"                         // for INP...
#include "gui/inputdevices/touchdisable/TouchDisableCustom.h"     // for Tou...
#include "gui/inputdevices/touchdisable/TouchDisableInterface.h"  // for Tou...
#include "gui/inputdevices/touchdisable/TouchDisableX11.h"        // for Tou...
#include "util/glib_casts.h"                                      // for wrap_v
#include "util/safe_casts.h"                                      // for as_unsigned

#include "InputContext.h"     // for Inp...
#include "config-features.h"  // for ENABLE_X11

using std::string;

HandRecognition::HandRecognition(InputContext* inputContext):
        inputContext(inputContext), settings(inputContext->getSettings()) {
#ifdef ENABLE_X11
    const char* sessionType = g_getenv("XDG_SESSION_TYPE");
    if (sessionType != nullptr && strcmp(sessionType, "x11") == 0) {
        x11Session = true;
    }
#endif

    reload();
}

HandRecognition::~HandRecognition() {
    // Enable touchscreen on quit application
    if (!touchState && enabled && touchImpl) {
        touchImpl->enableTouch();
    }

    delete touchImpl;
    touchImpl = nullptr;
}

/**
 * Reload settings
 */
void HandRecognition::reload() {
    SElement& touch = settings->getCustomElement("touch");

    // In Kaede the pen writes and the fingers move the page, unless said otherwise afterwards in the settings. Once for
    // all: Xournal++ has it the other way, and may have saved it so.
    bool chosen = false;
    if (!touch.getBool("penFirst", chosen)) {
        touch.setBool("penFirst", true);
        touch.setBool("disableTouch", true);
        touch.setInt("timeout", 800);
        settings->customSettingsChanged();
        settings->setTouchDrawingEnabled(false);
    }

    enabled = false;
    touch.getBool("disableTouch", enabled);

    if (!enabled) {
        delete touchImpl;
        touchImpl = nullptr;
        return;
    }

    disableTimeout = 800;
    touch.getInt("timeout", disableTimeout);
    if (disableTimeout < 500) {
        disableTimeout = 500;
    }

    delete touchImpl;
    touchImpl = nullptr;

    string disableMethod;
    touch.getString("method", disableMethod);
    if (disableMethod == "X11") {
        if (!x11Session) {
            g_warning("X11 Touch workaround is selected, but no X11 Session running!");
            enabled = false;
            return;
        }
#ifdef ENABLE_X11
        touchImpl = new TouchDisableX11();
#endif
    } else if (disableMethod == "custom") {
        string enableCommand;
        touch.getString("cmdEnable", enableCommand);
        string disableCommand;
        touch.getString("cmdDisable", disableCommand);

        touchImpl = new TouchDisableCustom(enableCommand, disableCommand);
    } else  // Auto detect
    {
#ifdef ENABLE_X11
        if (x11Session) {
            touchImpl = new TouchDisableX11();
        }
#endif
    }

    if (touchImpl) {
        touchImpl->init();
    }
}

/**
 * Called after the timeout
 *
 * @return true to call again
 */
auto HandRecognition::enableTimeout(HandRecognition* self) -> bool {
    gint64 now = g_get_monotonic_time() / 1000;
    gint64 lastPenActionTime = now - self->lastPenAction;
    if (self->penDown && lastPenActionTime < 10000) {
        // Writing, even if the pen does not move. After ten seconds, we must have missed that it was lifted.
        return true;
    }
    if (lastPenActionTime < 20) {
        // Pen action within the last 20ms, so simple restart timeout
        return true;
    }

    if (lastPenActionTime > self->disableTimeout) {
        // Timeout elapsed, enable touch again
        self->enableTouch();
        self->touchState = true;

        // Do not call again
        self->timer.consume();
        return false;
    }

    auto nextTime = static_cast<guint>(std::max<gint64>(20, self->disableTimeout - lastPenActionTime));

    self->timer.consume();
    self->timer = g_timeout_add(strict_cast<guint>(nextTime), xoj::util::wrap_v<enableTimeout>, self);

    // Do not call again, a new time is scheduled
    return false;
}

/**
 * There was a pen event, restart the timer
 */
void HandRecognition::penEvent() {
    lastPenAction = g_get_monotonic_time() / 1000;

    if (touchState) {
        touchState = false;
        if (enabled) {
            disableTouch();
        }
        timer = g_timeout_add(strict_cast<guint>(disableTimeout), xoj::util::wrap_v<enableTimeout>, this);
    }
}

/**
 * Enable touchscreen
 */
void HandRecognition::enableTouch() {
    g_debug("Fingers on");
    if (inputContext) {
        inputContext->unblockDevice(InputContext::DeviceType::TOUCHSCREEN);
        if (auto* view = inputContext->getView(); view && view->getControl()->getWindow()) {
            view->getControl()->getWindow()->setGtkTouchscreenScrollingForDeviceMapping();
        }
    }
    if (touchImpl && enabled) {
        touchImpl->enableTouch();
    }
}

/**
 * Disable touchscreen
 */
void HandRecognition::disableTouch() {
    g_debug("Fingers off");
    if (inputContext) {
        inputContext->blockDevice(InputContext::DeviceType::TOUCHSCREEN);
        // GTK scrolls with one finger by itself, before we see the event: the palm would still move the page
        if (auto* view = inputContext->getView(); view && view->getControl()->getWindow()) {
            view->getControl()->getWindow()->setGtkTouchscreenScrollingEnabled(false);
        }
    }
    if (touchImpl) {
        touchImpl->disableTouch();
    }
}

/**
 * An event from a device occurred
 */
void HandRecognition::event(const InputEvent& event) {
    if (!enabled) {
        return;
    }
    if (event.deviceClass == INPUT_DEVICE_PEN || event.deviceClass == INPUT_DEVICE_ERASER) {
        if (event.type == BUTTON_PRESS_EVENT && event.button == 1) {
            penDown = true;
        } else if (event.type == BUTTON_RELEASE_EVENT || event.type == PROXIMITY_OUT_EVENT || event.type == GRAB_BROKEN_EVENT) {
            penDown = false;
        }
        penEvent();
    }
}

void HandRecognition::unblock() {
    this->enableTouch();
    this->touchState = true;
}
