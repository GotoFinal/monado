// Copyright 2026, GotoFinal
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  How busy the GPU is, as its driver tells it.
 * @ingroup aux_util
 */

#include "xrt/xrt_config_os.h"

#include "util/u_misc.h"
#include "util/u_gpu_load.h"

#include <stdio.h>

#ifdef XRT_OS_LINUX

#include <dlfcn.h>

/*
 * What is needed of NVML (nvml.h), which is not there to build against
 * everywhere: all of its functions return zero on success.
 */

struct nvml_utilization
{
	//! Percent of the last sample period in which something ran on the GPU.
	unsigned int gpu;
	unsigned int memory;
};

typedef int (*nvml_init_fn)(void);
typedef int (*nvml_shutdown_fn)(void);
typedef int (*nvml_get_handle_fn)(unsigned int index, void **out_device);
typedef int (*nvml_get_name_fn)(void *device, char *name, unsigned int length);
typedef int (*nvml_get_utilization_fn)(void *device, struct nvml_utilization *out_utilization);

struct u_gpu_load
{
	void *lib;
	void *device;
	nvml_shutdown_fn shutdown;
	nvml_get_utilization_fn get_utilization;
};

struct u_gpu_load *
u_gpu_load_create(char *out_name, size_t name_size)
{
	void *lib = dlopen("libnvidia-ml.so.1", RTLD_NOW | RTLD_LOCAL);
	if (lib == NULL) {
		return NULL;
	}

	nvml_init_fn init = NULL;
	nvml_shutdown_fn shutdown = NULL;
	nvml_get_handle_fn get_handle = NULL;
	nvml_get_name_fn get_name = NULL;
	nvml_get_utilization_fn get_utilization = NULL;

	// The way around ISO C having no conversion from an object pointer to a function pointer.
	*(void **)&init = dlsym(lib, "nvmlInit_v2");
	*(void **)&shutdown = dlsym(lib, "nvmlShutdown");
	*(void **)&get_handle = dlsym(lib, "nvmlDeviceGetHandleByIndex_v2");
	*(void **)&get_name = dlsym(lib, "nvmlDeviceGetName");
	*(void **)&get_utilization = dlsym(lib, "nvmlDeviceGetUtilizationRates");

	if (init == NULL || shutdown == NULL || get_handle == NULL || get_utilization == NULL || init() != 0) {
		dlclose(lib);
		return NULL;
	}

	void *device = NULL;
	struct nvml_utilization utilization = {0};
	if (get_handle(0, &device) != 0 || get_utilization(device, &utilization) != 0) {
		shutdown();
		dlclose(lib);
		return NULL;
	}

	if (out_name != NULL && name_size > 0) {
		char name[96] = {0};
		if (get_name == NULL || get_name(device, name, sizeof(name)) != 0) {
			snprintf(name, sizeof(name), "an NVIDIA GPU");
		}
		snprintf(out_name, name_size, "%s (NVML)", name);
	}

	struct u_gpu_load *ugl = U_TYPED_CALLOC(struct u_gpu_load);
	ugl->lib = lib;
	ugl->device = device;
	ugl->shutdown = shutdown;
	ugl->get_utilization = get_utilization;

	return ugl;
}

bool
u_gpu_load_get(struct u_gpu_load *ugl, float *out_load)
{
	struct nvml_utilization utilization = {0};
	if (ugl == NULL || ugl->get_utilization(ugl->device, &utilization) != 0) {
		return false;
	}

	*out_load = (float)utilization.gpu / 100.0f;

	return true;
}

void
u_gpu_load_destroy(struct u_gpu_load **ugl_ptr)
{
	struct u_gpu_load *ugl = *ugl_ptr;
	if (ugl == NULL) {
		return;
	}

	ugl->shutdown();
	dlclose(ugl->lib);
	free(ugl);
	*ugl_ptr = NULL;
}

#else // !XRT_OS_LINUX

struct u_gpu_load *
u_gpu_load_create(char *out_name, size_t name_size)
{
	return NULL;
}

bool
u_gpu_load_get(struct u_gpu_load *ugl, float *out_load)
{
	return false;
}

void
u_gpu_load_destroy(struct u_gpu_load **ugl_ptr)
{
	*ugl_ptr = NULL;
}

#endif
