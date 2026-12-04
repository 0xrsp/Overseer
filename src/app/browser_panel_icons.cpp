// Browser panel toolbar buttons: icon-font glyphs (app/icons.h) in the shared Material icon button.
#include "app/browser_panel.h"
#include "app/icons.h"
#include "app/ui_widgets.h"

bool browser_icon_button(const char* id, BrowserIcon icon, bool enabled, const char* tip) {
    const char* glyph = ICON_MORE;
    switch (icon) {
        case BICON_BACK: glyph = ICON_BACK; break;
        case BICON_FORWARD: glyph = ICON_FORWARD; break;
        case BICON_RELOAD: glyph = ICON_REFRESH; break;
        case BICON_STOP: glyph = ICON_CLOSE; break;
        case BICON_MENU: glyph = ICON_MORE; break;
    }
    return ui_icon_button(id, glyph, tip, 0.0f, false, enabled);
}
