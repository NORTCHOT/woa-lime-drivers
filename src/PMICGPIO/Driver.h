// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2012-2014, 2016-2021 The Linux Foundation. All rights reserved.
 * Copyright (c) 2021-2022 Qualcomm Innovation Center, Inc. All rights reserved.
 * Copyright (c) 2026 NORTCHOT
 * 
 * This driver is based on the driver from the Linux kernel
 * Source: https://github.com/torvalds/linux/blob/master/drivers/pinctrl/qcom/pinctrl-spmi-gpio.c
 */
#pragma once

#include <ntddk.h>
#include <wdf.h>
#include <initguid.h>
#include <gpioclx.h>
#include <SPMI.h>
#include <PmicRegs.h>
#include "Trace.h"

EXTERN_C_START

#define PMIC_GPIO_TOTAL_PINS        0x0300
#define PMIC_GPIO_PINS_PER_BANK     64

#define PIN_POWER_KEY               0x0000
#define PIN_VOLUME_DOWN             0x0001
#define PIN_PMIC_GPIO_BASE          0x0200
#define PIN_PMIC_GPIO_BANK          (PIN_PMIC_GPIO_BASE / PMIC_GPIO_PINS_PER_BANK)
#define PM6125_GPIO_COUNT           9

#define PM6125_GPIO_PERIPH(n)       ((UINT16)(PM6125_GPIO_BASE + (((n) - 1) << 8)))

#define PMIC_INT_RT_STS             0x10
#define PMIC_INT_SET_TYPE           0x11
#define PMIC_INT_POL_HIGH           0x12
#define PMIC_INT_POL_LOW            0x13
#define PMIC_INT_LATCHED_CLR        0x14
#define PMIC_INT_EN_SET             0x15
#define PMIC_INT_EN_CLR             0x16
#define PMIC_INT_LATCHED_STS        0x18

#define PON_KPDPWR_BIT              0x01
#define PON_RESIN_BIT               0x02

#define PMIC_GPIO_REG_STATUS        0x08
#define PMIC_GPIO_REG_MODE_CTL      0x40
#define PMIC_GPIO_REG_DIG_PULL_CTL  0x42
#define PMIC_GPIO_REG_DIG_IN_CTL    0x43
#define PMIC_GPIO_REG_EN_CTL        0x46

#define PMIC_GPIO_ENABLE_BIT        0x80
#define PMIC_GPIO_PULL_UP_30UA      0x00
#define PMIC_GPIO_PULL_DOWN         0x04
#define PMIC_GPIO_PULL_DISABLE      0x05
#define PMIC_GPIO_INT_BIT           0x01
#define PMIC_MAX_TRACKED_PINS       (2 + PM6125_GPIO_COUNT)

typedef struct _PMIC_PIN_STATE
{
    BOOLEAN ActiveBoth;
    BOOLEAN LastLevel;
} PMIC_PIN_STATE, *PPMIC_PIN_STATE;

typedef struct _PMICGPIO_DEVICE_CONTEXT
{
    WDFDEVICE Device;
    WDFIOTARGET SpmiIoTarget;
    SPMI_INTERFACE Spmi;
    WDFWAITLOCK ConfigLock;
    UINT8 PonEnabledMask;
    UINT16 GpioEnabledMask;
    PMIC_PIN_STATE PinStates[PMIC_MAX_TRACKED_PINS];
} PMICGPIO_DEVICE_CONTEXT, *PPMICGPIO_DEVICE_CONTEXT;

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD PMICGPIOEvtDeviceAdd;
EVT_WDF_OBJECT_CONTEXT_CLEANUP PMICGPIOEvtDriverContextCleanup;
EVT_WDF_DRIVER_UNLOAD PMICGPIOEvtDriverUnload;

GPIO_CLIENT_PREPARE_CONTROLLER PMICGPIOPrepareController;
GPIO_CLIENT_RELEASE_CONTROLLER PMICGPIOReleaseController;
GPIO_CLIENT_QUERY_CONTROLLER_BASIC_INFORMATION PMICGPIOQueryControllerBasicInformation;
GPIO_CLIENT_START_CONTROLLER PMICGPIOStartController;
GPIO_CLIENT_STOP_CONTROLLER PMICGPIOStopController;
GPIO_CLIENT_CONNECT_IO_PINS PMICGPIOConnectIoPins;
GPIO_CLIENT_DISCONNECT_IO_PINS PMICGPIODisconnectIoPins;
GPIO_CLIENT_READ_PINS PMICGPIOReadGpioPins;
GPIO_CLIENT_WRITE_PINS PMICGPIOWriteGpioPins;
GPIO_CLIENT_ENABLE_INTERRUPT PMICGPIOEnableInterrupt;
GPIO_CLIENT_DISABLE_INTERRUPT PMICGPIODisableInterrupt;
GPIO_CLIENT_RECONFIGURE_INTERRUPT PMICGPIOReconfigureInterrupt;
GPIO_CLIENT_MASK_INTERRUPTS PMICGPIOMaskInterrupts;
GPIO_CLIENT_UNMASK_INTERRUPT PMICGPIOUnmaskInterrupt;
GPIO_CLIENT_QUERY_ACTIVE_INTERRUPTS PMICGPIOQueryActiveInterrupts;
GPIO_CLIENT_CLEAR_ACTIVE_INTERRUPTS PMICGPIOClearActiveInterrupts;

EXTERN_C_END
