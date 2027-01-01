/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * X11 StatusNotifierItem (freedesktop SNI / KDE StatusNotifierWatcher) support
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#ifndef FREERDP_CLIENT_X11_SNI_H
#define FREERDP_CLIENT_X11_SNI_H

#include <winpr/wtypes.h>
#include <winpr/synch.h>

typedef struct xf_sni xfSni;

/* Local window actions never share a key with a Windows NotifyIcon. */
#define XF_SNI_LOCAL_BIT (1ULL << 63)

/** Create a new SNI manager (spawns its own worker thread and GMainContext). */
xfSni* xf_sni_new(void);

/** Stop the worker, unregister every item and release all resources. */
void xf_sni_free(xfSni* sni);

/**
 * Create or update the item identified by @key.
 * @argb is copied (0xAARRGGBB host order) before the call returns and is not
 * referenced afterwards. @visible selects Active (TRUE) / Passive (FALSE).
 */
void xf_sni_update(xfSni* sni, UINT64 key, UINT32 width, UINT32 height, const UINT32* argb,
                   BOOL visible);

/** Remove the item identified by @key, unregistering it from the watcher. */
void xf_sni_remove(xfSni* sni, UINT64 key);

/** WinPR auto-reset event signalled while clicked keys are pending. */
HANDLE xf_sni_event(xfSni* sni);

/** Pop one clicked key from the bounded queue. Returns FALSE when empty. */
BOOL xf_sni_pop(xfSni* sni, UINT64* key);

#endif /* FREERDP_CLIENT_X11_SNI_H */
