// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2012-2015, 2017, 2021, The Linux Foundation. All rights reserved.
 * Copyright (c) 2026 NORTCHOT
 * 
 * This driver is based on the driver from the Linux kernel
 * Source: https://github.com/torvalds/linux/blob/master/drivers/mfd/qcom-spmi-pmic.c
 */
#pragma once

#include <SPMI.h>

EXTERN_C_START

#define SPMI_REG_VERSION            0x0000
#define SPMI_VERSION_V5             0x50000000
#define SPMI_VERSION_V7             0x70000000

#define SPMI_APID_MAP_OFFSET        0x0900
#define SPMI_OWNERSHIP_OFFSET       0x0700

#define SPMI_CH_STRIDE              0x4
#define SPMI_OBS_CH_STRIDE          0x80
#define SPMI_CHN_CH_STRIDE          0x10000

#define SPMI_REG_CMD0               0x00
#define SPMI_REG_STATUS             0x08
#define SPMI_REG_WDATA0             0x10
#define SPMI_REG_WDATA1             0x14
#define SPMI_REG_RDATA0             0x18
#define SPMI_REG_RDATA1             0x1C

#define SPMI_PIC_ACC_ENABLE_OFFSET  0x0100
#define SPMI_PIC_IRQ_CLEAR_OFFSET   0x0108
#define SPMI_PIC_ACC_ENABLE_BIT     0x01

#define SPMI_STATUS_DONE            0x01
#define SPMI_STATUS_FAILURE         0x02
#define SPMI_STATUS_DENIED          0x04
#define SPMI_STATUS_DROPPED         0x08
#define SPMI_STATUS_ERROR_MASK      (SPMI_STATUS_FAILURE | SPMI_STATUS_DENIED | SPMI_STATUS_DROPPED)

#define SPMI_MAX_SLAVES             16
#define SPMI_MAX_PERIPH             512
#define SPMI_MAX_TRANS_BYTES        8
#define SPMI_MAX_PPID               0x1000
#define SPMI_APID_VALID             0x8000

#define SPMI_CMD_EXT_REG_WRITE_LONG 0x00
#define SPMI_CMD_EXT_REG_READ_LONG  0x01
#define SPMI_FMT_CMD(opc, addr, bc) ((((ULONG)(opc)) << 27) | (((ULONG)(addr) & 0xFF) << 4) | ((ULONG)(bc) & 0x7))

#define SPMI_EE_APSS                0
#define SPMI_POLL_TIMEOUT_US        5000

#define SPMI_COMBINED_MIN_LENGTH    (SPMI_OBSRVR_OFFSET + SPMI_OBSRVR_LENGTH)
#define SPMI_CNFG_OFFSET            0x0000A000
#define SPMI_CNFG_LENGTH            0x00026000
#define SPMI_CORE_OFFSET            0x00040000
#define SPMI_CORE_LENGTH            0x00001100
#define SPMI_CHNLS_OFFSET           0x00200000
#define SPMI_CHNLS_LENGTH           0x02000000
#define SPMI_OBSRVR_OFFSET          0x02200000
#define SPMI_OBSRVR_LENGTH          0x00100000

typedef struct _APID_DATA
{
    UINT16 Ppid;
    UINT8 WriteEe;
    UINT8 IrqEe;
} APID_DATA, *PAPID_DATA;

typedef struct _DEVICE_CONTEXT
{
    WDFDEVICE Device;
    WDFSPINLOCK IoLock;
    PUCHAR Core;
    ULONG CoreLength;
    PUCHAR Chnls;
    ULONG ChnlsLength;
    PUCHAR Obsrvr;
    ULONG ObsrvrLength;
    PUCHAR Cnfg;
    ULONG CnfgLength;
    UINT16 PpidToApid[SPMI_MAX_PPID];
    UINT16 PpidToIrqApid[SPMI_MAX_PPID];
    APID_DATA ApidData[SPMI_MAX_PERIPH];
} DEVICE_CONTEXT, *PDEVICE_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DEVICE_CONTEXT, DeviceGetContext)

EVT_WDF_DEVICE_PREPARE_HARDWARE SPMIPrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE SPMIReleaseHardware;

NTSTATUS
SPMICreateDevice(
    _Inout_ PWDFDEVICE_INIT DeviceInit
    );

EXTERN_C_END
