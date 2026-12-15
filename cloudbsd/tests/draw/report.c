/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 *
 * CloudBSD private fork (FORK-NOTES.md).
 *
 * The JSON Lines output of nvk-nvrm-draw: one object per step, then the
 * verdict.  A step names its run (the path and the case) once it has one.
 */
#include <stdarg.h>
#include <stdio.h>

#include "draw.h"

static char failed_step[RUN_LABEL_MAX + 64];
static char current_run[RUN_LABEL_MAX];

const char *
result_name(VkResult r)
{
	switch (r) {
	case VK_SUCCESS: return ("VK_SUCCESS");
	case VK_NOT_READY: return ("VK_NOT_READY");
	case VK_TIMEOUT: return ("VK_TIMEOUT");
	case VK_ERROR_OUT_OF_HOST_MEMORY: return ("VK_ERROR_OUT_OF_HOST_MEMORY");
	case VK_ERROR_OUT_OF_DEVICE_MEMORY: return ("VK_ERROR_OUT_OF_DEVICE_MEMORY");
	case VK_ERROR_INITIALIZATION_FAILED: return ("VK_ERROR_INITIALIZATION_FAILED");
	case VK_ERROR_DEVICE_LOST: return ("VK_ERROR_DEVICE_LOST");
	case VK_ERROR_MEMORY_MAP_FAILED: return ("VK_ERROR_MEMORY_MAP_FAILED");
	case VK_ERROR_FEATURE_NOT_PRESENT: return ("VK_ERROR_FEATURE_NOT_PRESENT");
	case VK_ERROR_FORMAT_NOT_SUPPORTED: return ("VK_ERROR_FORMAT_NOT_SUPPORTED");
	case VK_ERROR_INCOMPATIBLE_DRIVER: return ("VK_ERROR_INCOMPATIBLE_DRIVER");
	case VK_ERROR_UNKNOWN: return ("VK_ERROR_UNKNOWN");
	default: return ("VK_RESULT_OTHER");
	}
}

/* The label of the run the next steps belong to; NULL for none. */
void
report_run(const char *label)
{
	snprintf(current_run, sizeof(current_run), "%s", label != NULL ? label : "");
}

const char *
report_failed_step(void)
{
	return (failed_step);
}

/* One step: its name and result, and the reason when it failed. */
int
step(const char *name, VkResult r, const char *reason)
{
	if (r != VK_SUCCESS && failed_step[0] == '\0')
		snprintf(failed_step, sizeof(failed_step), "%s%s%s", current_run,
		    current_run[0] != '\0' ? " " : "", name);
	printf("{\"schema\":\"" SCHEMA "\",\"run\":\"%s\",\"step\":\"%s\","
	    "\"result\":\"%s\",\"code\":%d,\"reason\":\"%s\"}\n", current_run,
	    name, result_name(r), (int)r, r == VK_SUCCESS ? "" : reason);
	fflush(stdout);
	return (r == VK_SUCCESS ? 0 : 1);
}

/* One more object of the output: the body after the schema member. */
void
report_object(const char *fmt, ...)
{
	va_list ap;

	printf("{\"schema\":\"" SCHEMA "\",\"run\":\"%s\",", current_run);
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
	printf("}\n");
	fflush(stdout);
}

void
verdict(const char *what, bool ok)
{
	printf("{\"schema\":\"" SCHEMA "\",\"verdict\":\"%s%s%s\",\"ok\":%s}\n",
	    what, failed_step[0] != '\0' ? ": " : "", failed_step,
	    ok ? "true" : "false");
	fflush(stdout);
}
