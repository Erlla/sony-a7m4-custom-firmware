/* Unified plugin loader <-> monolithic plugin contract (ILCE-7M4 6.02).
 *
 * All binaries loaded by appFw.so / liba7iv_loader.so MUST have zero
 * .init_array / .fini_array constructors. appFw.so calls a7iv_loader_init()
 * after dlopen() returns (outside glibc _dl_load_lock), and liba7iv_loader.so
 * calls a7iv_plugin_init() for each installed plugin .so.
 */
#ifndef A7IV_PLUGIN_ABI_H
#define A7IV_PLUGIN_ABI_H

#include <stdint.h>

#define A7IV_LOADER_ENTRY_SYM     "a7iv_loader_init"
#define A7IV_PLUGIN_ENTRY_SYM     "a7iv_plugin_init"
#define A7IV_PLUGIN_API_VERSION   1u

#define A7IV_LOADER_PATH_LOG      "/log/liba7iv_loader.so"
#define A7IV_LOADER_PATH_USR      "/usr/lib/liba7iv_loader.so"
#define A7IV_PLUGIN_DIR_LOG       "/log"
#define A7IV_PLUGIN_DIR_USR       "/usr/lib"
#define A7IV_DISABLE_PLUGINS_PATH "/log/disable_plugins"
#define A7IV_ENABLE_DEV_RELOAD    "/log/enable_dev_reload"

/* Unique entry exported by liba7iv_loader.so */
typedef int (*a7iv_loader_init_fn)(uintptr_t appfw_base, void *bridge);

/* Unique entry exported by each monolithic plugin (librawrec.so, libclk.so, ...) */
typedef int (*a7iv_plugin_init_fn)(uintptr_t appfw_base, void *bridge);

#endif /* A7IV_PLUGIN_ABI_H */
