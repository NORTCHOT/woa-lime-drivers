// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2012-2015, 2017, 2021, The Linux Foundation. All rights reserved.
 * Copyright (c) 2026 NORTCHOT
 */
#pragma once

#include <ntddk.h>
#include <wdf.h>
#include <initguid.h>
#include "Device.h"
#include "Trace.h"

#define PMIC_POOL_TAG 'CIMP'

EXTERN_C_START

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD PMICEvtDeviceAdd;
EVT_WDF_OBJECT_CONTEXT_CLEANUP PMICEvtDriverContextCleanup;

EXTERN_C_END
