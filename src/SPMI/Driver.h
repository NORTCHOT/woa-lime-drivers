// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2012-2015, 2017, 2021, The Linux Foundation. All rights reserved.
 * Copyright (c) 2026 NORTCHOT
 *
 * This driver is based on the driver from the Linux kernel
 * Source: https://github.com/torvalds/linux/blob/master/drivers/mfd/qcom-spmi-pmic.c
 */
#pragma once
#include <ntddk.h>
#include <wdf.h>
#include <initguid.h>
#include "Device.h"
#include "Trace.h"
EXTERN_C_START
DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD SPMIEvtDeviceAdd;
EVT_WDF_OBJECT_CONTEXT_CLEANUP SPMIEvtDriverContextCleanup;
EXTERN_C_END