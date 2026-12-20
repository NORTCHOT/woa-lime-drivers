// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2014, The Linux Foundation. All rights reserved.
 * Copyright (c) 2026 NORTCHOT
 * 
 * This driver is based on the driver from the Linux kernel
 * Source: https://github.com/torvalds/linux/blob/master/drivers/spmi/spmi-pmic-arb.c
 */
#pragma once

#include <SPMI.h>
#include <PmicRegs.h>

EXTERN_C_START

#define MAX_PMIC_NUMBER     16
#define PMIC_REVID_BYTES    6

typedef struct _PMIC_INFO
{
    UINT32 Index;
    UINT8 SlaveId[2];
    UINT8 RevId[PMIC_REVID_BYTES];
} PMIC_INFO, *PPMIC_INFO;

typedef struct _DEVICE_CONTEXT
{
    WDFDEVICE Device;
    WDFIOTARGET SpmiIoTarget;
    SPMI_INTERFACE Spmi;
    UINT32 PmicCount;
    PMIC_INFO PmicList[MAX_PMIC_NUMBER];
} DEVICE_CONTEXT, *PDEVICE_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DEVICE_CONTEXT, DeviceGetContext)

EVT_WDF_DEVICE_PREPARE_HARDWARE PMICPrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE PMICReleaseHardware;

NTSTATUS
PMICCreateDevice(
    _Inout_ PWDFDEVICE_INIT DeviceInit
    );

EXTERN_C_END
