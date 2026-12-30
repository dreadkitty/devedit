/* DevEdit 0.6.1 — native GTK code editor
 * C11, GTK 3 and GtkSourceView 4. Local workspaces and preferences.
 * Zero telemetry. Apache-2.0 license. Original authors: Qwen and DeepSeek.
 *
 * Build with:
 *   meson setup build
 *   meson compile -C build
 *   meson test -C build --print-errorlogs
 */

#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>