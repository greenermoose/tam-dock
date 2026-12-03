/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef FORECAST_IO_H
#define FORECAST_IO_H

#include <tam.h>
#include "dock-json.h"

dock_json *forecast_parse(const char *bytes, size_t n);
int forecast_cache_open(const char *path);
dock_json *forecast_cache_read(int dir, const char *name, size_t cap, bool private);
void forecast_cache_write(const char *path, const char *name, size_t cap, dock_json *cache);
char *forecast_helper(const char *command);
tam_exec_proc_t *forecast_start(const char *const args[], int ms, size_t cap,
	bool desktop_helper, tam_exec_done_fn done, void *data);
tam_exec_proc_t *forecast_fetch(const char *url, unsigned seconds, size_t cap,
	tam_exec_done_fn done, void *data);

#endif
