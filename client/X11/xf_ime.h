/* SPDX-License-Identifier: Apache-2.0 */
#ifndef FREERDP_CLIENT_X11_IME_H
#define FREERDP_CLIENT_X11_IME_H
#include "xf_rail.h"

void xf_ime_reset(xfContext* xfc);
/* Event loop holds X11 lock; called on verified changes of focus scope. */
void xf_ime_external(xfContext* xfc, BOOL external);
void xf_ime_key(xfContext* xfc, Window target, KeySym key, unsigned int modifiers);
void xf_ime_click(xfContext* xfc, Window target);
/* Both X11 and railWindows locks held. */
void xf_ime_reevaluate_locked(xfContext* xfc);
void xf_ime_restore(xfContext* xfc, xfAppWindow* window);
#endif
