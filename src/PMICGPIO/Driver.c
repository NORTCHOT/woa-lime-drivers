// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2012-2014, 2016-2021 The Linux Foundation. All rights reserved.
 * Copyright (c) 2021-2022 Qualcomm Innovation Center, Inc. All rights reserved.
 * Copyright (c) 2026 NORTCHOT
 * 
 * This driver is based on the driver from the Linux kernel
 * Source: https://github.com/torvalds/linux/blob/master/drivers/pinctrl/qcom/pinctrl-spmi-gpio.c
 */
#include "Driver.h"
#include "Driver.tmh"

#ifdef ALLOC_PRAGMA
#pragma alloc_text (INIT, DriverEntry)
#pragma alloc_text (PAGE, PMICGPIOEvtDeviceAdd)
#pragma alloc_text (PAGE, PMICGPIOEvtDriverContextCleanup)
#pragma alloc_text (PAGE, PMICGPIOEvtDriverUnload)
#endif

static BOOLEAN
PmicGpioMapPin(
    _In_ PIN_NUMBER PinNumber,
    _Out_ PUINT16 PeriphBase,
    _Out_ PUINT8 BitMask,
    _Out_ PBOOLEAN IsPon,
    _Out_ PUINT8 Slot
    )
{
    if (PinNumber == PIN_POWER_KEY) {
        *PeriphBase = PM6125_PON_BASE;
        *BitMask = PON_KPDPWR_BIT;
        *IsPon = TRUE;
        *Slot = 0;
        return TRUE;
    }

    if (PinNumber == PIN_VOLUME_DOWN) {
        *PeriphBase = PM6125_PON_BASE;
        *BitMask = PON_RESIN_BIT;
        *IsPon = TRUE;
        *Slot = 1;
        return TRUE;
    }

    if (PinNumber > PIN_PMIC_GPIO_BASE && PinNumber <= (PIN_PMIC_GPIO_BASE + PM6125_GPIO_COUNT)) {
        UINT16 gpioNum = (UINT16)(PinNumber - PIN_PMIC_GPIO_BASE);
        *PeriphBase = PM6125_GPIO_PERIPH(gpioNum);
        *BitMask = PMIC_GPIO_INT_BIT;
        *IsPon = FALSE;
        *Slot = (UINT8)(1 + gpioNum);
        return TRUE;
    }

    return FALSE;
}

static BOOLEAN
PmicGpioIsActiveBoth(
    _In_ KINTERRUPT_POLARITY Polarity
    )
{
    return (Polarity == InterruptActiveBoth ||
            Polarity == InterruptActiveBothTriggerLow ||
            Polarity == InterruptActiveBothTriggerHigh);
}

static NTSTATUS
PmicGpioClearPinInterrupt(
    _In_ PPMICGPIO_DEVICE_CONTEXT Ctx,
    _In_ UINT16 PeriphBase,
    _In_ UINT8 ClearMask
    )
{
    PVOID spmiCtx = Ctx->Spmi.Interface.Context;
    NTSTATUS status;

    status = Ctx->Spmi.Write(spmiCtx, PM6125_SID_PRIMARY, (UINT16)(PeriphBase + PMIC_INT_LATCHED_CLR), &ClearMask, 1);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    return Ctx->Spmi.ClearInterrupt(spmiCtx, PM6125_SID_PRIMARY, PeriphBase, ClearMask);
}

static NTSTATUS
PmicGpioReadPinLevel(
    _In_ PPMICGPIO_DEVICE_CONTEXT Ctx,
    _In_ UINT16 PeriphBase,
    _In_ UINT8 BitMask,
    _In_ BOOLEAN IsPon,
    _Out_ PBOOLEAN Level
    )
{
    PVOID spmiCtx = Ctx->Spmi.Interface.Context;
    UINT16 reg = IsPon ? (UINT16)(PeriphBase + PMIC_INT_RT_STS) : (UINT16)(PeriphBase + PMIC_GPIO_REG_STATUS);
    UINT8 val = 0;
    NTSTATUS status;

    status = Ctx->Spmi.Read(spmiCtx, PM6125_SID_PRIMARY, reg, &val, 1);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    *Level = ((val & BitMask) != 0);
    return STATUS_SUCCESS;
}

static VOID
PmicGpioSilencePeripheral(
    _In_ PPMICGPIO_DEVICE_CONTEXT Ctx,
    _In_ UINT16 PeriphBase
    )
{
    PVOID spmiCtx = Ctx->Spmi.Interface.Context;
    UINT8 allMask = 0xFF;

    Ctx->Spmi.SetInterruptEnabled(spmiCtx, PM6125_SID_PRIMARY, PeriphBase, FALSE);
    Ctx->Spmi.Write(spmiCtx, PM6125_SID_PRIMARY, (UINT16)(PeriphBase + PMIC_INT_EN_CLR), &allMask, 1);
    PmicGpioClearPinInterrupt(Ctx, PeriphBase, allMask);
}

static NTSTATUS
PmicGpioConfigureInputPin(
    _In_ PPMICGPIO_DEVICE_CONTEXT Ctx,
    _In_ UINT16 GpioNum,
    _In_ UCHAR PullConfiguration
    )
{
    PVOID spmiCtx = Ctx->Spmi.Interface.Context;
    UINT16 base = PM6125_GPIO_PERIPH(GpioNum);
    UINT8 val;
    NTSTATUS status;

    val = 0;
    status = Ctx->Spmi.Write(spmiCtx, PM6125_SID_PRIMARY, (UINT16)(base + PMIC_GPIO_REG_MODE_CTL), &val, 1);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    val = PMIC_GPIO_ENABLE_BIT;
    status = Ctx->Spmi.Write(spmiCtx, PM6125_SID_PRIMARY, (UINT16)(base + PMIC_GPIO_REG_DIG_IN_CTL), &val, 1);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    if (PullConfiguration != GPIO_PIN_PULL_CONFIGURATION_DEFAULT) {
        if (PullConfiguration == GPIO_PIN_PULL_CONFIGURATION_PULLUP) {
            val = PMIC_GPIO_PULL_UP_30UA;
        } else if (PullConfiguration == GPIO_PIN_PULL_CONFIGURATION_PULLDOWN) {
            val = PMIC_GPIO_PULL_DOWN;
        } else {
            val = PMIC_GPIO_PULL_DISABLE;
        }

        status = Ctx->Spmi.Write(spmiCtx, PM6125_SID_PRIMARY, (UINT16)(base + PMIC_GPIO_REG_DIG_PULL_CTL), &val, 1);
        if (!NT_SUCCESS(status)) {
            return status;
        }
    }

    val = PMIC_GPIO_ENABLE_BIT;
    return Ctx->Spmi.Write(spmiCtx, PM6125_SID_PRIMARY, (UINT16)(base + PMIC_GPIO_REG_EN_CTL), &val, 1);
}

/* Caller must hold Ctx->ConfigLock. */
static NTSTATUS
PmicGpioConfigureInterrupt(
    _In_ PPMICGPIO_DEVICE_CONTEXT Ctx,
    _In_ UINT16 PeriphBase,
    _In_ UINT8 BitMask,
    _In_ KINTERRUPT_MODE InterruptMode,
    _In_ KINTERRUPT_POLARITY Polarity,
    _In_ BOOLEAN MaskDuringChange
    )
{
    PVOID spmiCtx = Ctx->Spmi.Interface.Context;
    UINT8 enSet = 0;
    UINT8 setType = 0;
    UINT8 polHigh = 0;
    UINT8 polLow = 0;
    BOOLEAN wasEnabled = FALSE;
    BOOLEAN activeBoth = PmicGpioIsActiveBoth(Polarity);
    NTSTATUS status;

    if (MaskDuringChange) {
        status = Ctx->Spmi.Read(spmiCtx, PM6125_SID_PRIMARY, (UINT16)(PeriphBase + PMIC_INT_EN_SET), &enSet, 1);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        wasEnabled = ((enSet & BitMask) != 0);
        if (wasEnabled) {
            status = Ctx->Spmi.Write(spmiCtx, PM6125_SID_PRIMARY, (UINT16)(PeriphBase + PMIC_INT_EN_CLR), &BitMask, 1);
            if (!NT_SUCCESS(status)) {
                return status;
            }
        }
    }

    status = Ctx->Spmi.Read(spmiCtx, PM6125_SID_PRIMARY, (UINT16)(PeriphBase + PMIC_INT_SET_TYPE), &setType, 1);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    status = Ctx->Spmi.Read(spmiCtx, PM6125_SID_PRIMARY, (UINT16)(PeriphBase + PMIC_INT_POL_HIGH), &polHigh, 1);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    status = Ctx->Spmi.Read(spmiCtx, PM6125_SID_PRIMARY, (UINT16)(PeriphBase + PMIC_INT_POL_LOW), &polLow, 1);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    if (activeBoth) {
        setType |= BitMask;
        polHigh |= BitMask;
        polLow |= BitMask;
    } else {
        if (InterruptMode == Latched) {
            setType |= BitMask;
        } else {
            setType &= (UINT8)~BitMask;
        }

        if (Polarity == InterruptActiveHigh) {
            polHigh |= BitMask;
            polLow &= (UINT8)~BitMask;
        } else {
            polHigh &= (UINT8)~BitMask;
            polLow |= BitMask;
        }
    }

    status = Ctx->Spmi.Write(spmiCtx, PM6125_SID_PRIMARY, (UINT16)(PeriphBase + PMIC_INT_SET_TYPE), &setType, 1);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    if (!activeBoth && Polarity == InterruptActiveHigh) {
        status = Ctx->Spmi.Write(spmiCtx, PM6125_SID_PRIMARY, (UINT16)(PeriphBase + PMIC_INT_POL_LOW), &polLow, 1);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        status = Ctx->Spmi.Write(spmiCtx, PM6125_SID_PRIMARY, (UINT16)(PeriphBase + PMIC_INT_POL_HIGH), &polHigh, 1);
    } else {
        status = Ctx->Spmi.Write(spmiCtx, PM6125_SID_PRIMARY, (UINT16)(PeriphBase + PMIC_INT_POL_HIGH), &polHigh, 1);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        status = Ctx->Spmi.Write(spmiCtx, PM6125_SID_PRIMARY, (UINT16)(PeriphBase + PMIC_INT_POL_LOW), &polLow, 1);
    }
    if (!NT_SUCCESS(status)) {
        return status;
    }

    status = PmicGpioClearPinInterrupt(Ctx, PeriphBase, BitMask);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    if (wasEnabled) {
        status = Ctx->Spmi.Write(spmiCtx, PM6125_SID_PRIMARY, (UINT16)(PeriphBase + PMIC_INT_EN_SET), &BitMask, 1);
    }

    return status;
}

static NTSTATUS
PmicGpioArmLevelPin(
    _In_ PPMICGPIO_DEVICE_CONTEXT Ctx,
    _In_ UINT16 PeriphBase,
    _In_ UINT8 BitMask,
    _In_ BOOLEAN CurrentLevel,
    _In_ BOOLEAN MaskDuringChange
    )
{
    return PmicGpioConfigureInterrupt(
        Ctx,
        PeriphBase,
        BitMask,
        LevelSensitive,
        CurrentLevel ? InterruptActiveLow : InterruptActiveHigh,
        MaskDuringChange
        );
}

static NTSTATUS
PmicGpioProcessActivePin(
    _In_ PPMICGPIO_DEVICE_CONTEXT Ctx,
    _In_ UINT16 PeriphBase,
    _In_ UINT8 BitMask,
    _In_ BOOLEAN IsPon,
    _In_ UINT8 Slot,
    _In_ UINT8 Latched,
    _Out_ PBOOLEAN Active,
    _Out_ PBOOLEAN ShouldClear
    )
{
    BOOLEAN level = FALSE;
    NTSTATUS status;

    *Active = FALSE;
    *ShouldClear = FALSE;

    if ((Latched & BitMask) == 0) {
        return STATUS_SUCCESS;
    }

    if (Ctx->PinStates[Slot].ActiveBoth) {
        status = PmicGpioReadPinLevel(Ctx, PeriphBase, BitMask, IsPon, &level);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        if (level == Ctx->PinStates[Slot].LastLevel) {
            /* Sub-ISR pulse already returned to idle; drop and clear latch. */
            *ShouldClear = TRUE;
            return STATUS_SUCCESS;
        }
    }

    *Active = TRUE;
    return STATUS_SUCCESS;
}

static NTSTATUS
PmicGpioAcknowledgePin(
    _In_ PPMICGPIO_DEVICE_CONTEXT Ctx,
    _In_ PIN_NUMBER PinNumber
    )
{
    UINT16 base;
    UINT8 bitMask;
    BOOLEAN isPon;
    UINT8 slot;

    if (!PmicGpioMapPin(PinNumber, &base, &bitMask, &isPon, &slot)) {
        return STATUS_INVALID_PARAMETER;
    }

    if (Ctx->PinStates[slot].ActiveBoth) {
        Ctx->PinStates[slot].LastLevel = !Ctx->PinStates[slot].LastLevel;
        return PmicGpioArmLevelPin(Ctx, base, bitMask, Ctx->PinStates[slot].LastLevel, FALSE);
    }

    return PmicGpioClearPinInterrupt(Ctx, base, bitMask);
}

NTSTATUS
DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath
    )
{
    WDFDRIVER driver;
    WDF_DRIVER_CONFIG config;
    WDF_OBJECT_ATTRIBUTES attributes;
    GPIO_CLIENT_REGISTRATION_PACKET packet;
    NTSTATUS status;

    WPP_INIT_TRACING(DriverObject, RegistryPath);

    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.EvtCleanupCallback = PMICGPIOEvtDriverContextCleanup;

    WDF_DRIVER_CONFIG_INIT(&config, PMICGPIOEvtDeviceAdd);
    config.EvtDriverUnload = PMICGPIOEvtDriverUnload;

    status = WdfDriverCreate(DriverObject, RegistryPath, &attributes, &config, &driver);
    if (!NT_SUCCESS(status)) {
        WPP_CLEANUP(DriverObject);
        return status;
    }

    RtlZeroMemory(&packet, sizeof(packet));
    packet.Version = GPIO_CLIENT_VERSION;
    packet.Size = sizeof(packet);
    packet.ControllerContextSize = sizeof(PMICGPIO_DEVICE_CONTEXT);

    packet.CLIENT_PrepareController = PMICGPIOPrepareController;
    packet.CLIENT_ReleaseController = PMICGPIOReleaseController;
    packet.CLIENT_QueryControllerBasicInformation = PMICGPIOQueryControllerBasicInformation;
    packet.CLIENT_StartController = PMICGPIOStartController;
    packet.CLIENT_StopController = PMICGPIOStopController;
    packet.CLIENT_ConnectIoPins = PMICGPIOConnectIoPins;
    packet.CLIENT_DisconnectIoPins = PMICGPIODisconnectIoPins;
    packet.CLIENT_ReadGpioPins = PMICGPIOReadGpioPins;
    packet.CLIENT_WriteGpioPins = PMICGPIOWriteGpioPins;
    packet.CLIENT_EnableInterrupt = PMICGPIOEnableInterrupt;
    packet.CLIENT_DisableInterrupt = PMICGPIODisableInterrupt;
    packet.CLIENT_ReconfigureInterrupt = PMICGPIOReconfigureInterrupt;
    packet.CLIENT_MaskInterrupts = PMICGPIOMaskInterrupts;
    packet.CLIENT_UnmaskInterrupt = PMICGPIOUnmaskInterrupt;
    packet.CLIENT_QueryActiveInterrupts = PMICGPIOQueryActiveInterrupts;
    packet.CLIENT_ClearActiveInterrupts = PMICGPIOClearActiveInterrupts;

    status = GPIO_CLX_RegisterClient(driver, &packet, RegistryPath);
    if (!NT_SUCCESS(status)) {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DRIVER, "GPIO_CLX_RegisterClient failed %!STATUS!", status);
    }

    return status;
}

NTSTATUS
PMICGPIOEvtDeviceAdd(
    _In_ WDFDRIVER Driver,
    _Inout_ PWDFDEVICE_INIT DeviceInit
    )
{
    WDF_OBJECT_ATTRIBUTES deviceAttributes;
    WDFDEVICE device;
    NTSTATUS status;

    PAGED_CODE();

    status = GPIO_CLX_ProcessAddDevicePreDeviceCreate(Driver, DeviceInit, &deviceAttributes);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    status = WdfDeviceCreate(&DeviceInit, &deviceAttributes, &device);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    status = GPIO_CLX_ProcessAddDevicePostDeviceCreate(Driver, device);
    return status;
}

VOID
PMICGPIOEvtDriverContextCleanup(
    _In_ WDFOBJECT DriverObject
    )
{
    UNREFERENCED_PARAMETER(DriverObject);
    PAGED_CODE();

    WPP_CLEANUP(WdfDriverWdmGetDriverObject((WDFDRIVER)DriverObject));
}

VOID
PMICGPIOEvtDriverUnload(
    _In_ WDFDRIVER Driver
    )
{
    PAGED_CODE();
    GPIO_CLX_UnregisterClient(Driver);
}

_Use_decl_annotations_
NTSTATUS
PMICGPIOPrepareController(
    WDFDEVICE Device,
    PVOID Context,
    WDFCMRESLIST ResourcesRaw,
    WDFCMRESLIST ResourcesTranslated
    )
{
    PPMICGPIO_DEVICE_CONTEXT ctx = (PPMICGPIO_DEVICE_CONTEXT)Context;
    WDF_OBJECT_ATTRIBUTES objAttrs;
    WDF_IO_TARGET_OPEN_PARAMS openParams;
    DECLARE_CONST_UNICODE_STRING(spmiName, SPMI_SYMBOLIC_NAME_STRING);
    NTSTATUS status;

    UNREFERENCED_PARAMETER(ResourcesRaw);
    UNREFERENCED_PARAMETER(ResourcesTranslated);

    ctx->Device = Device;
    ctx->PonEnabledMask = 0;
    ctx->GpioEnabledMask = 0;
    RtlZeroMemory(ctx->PinStates, sizeof(ctx->PinStates));

    WDF_OBJECT_ATTRIBUTES_INIT(&objAttrs);
    objAttrs.ParentObject = Device;

    status = WdfWaitLockCreate(&objAttrs, &ctx->ConfigLock);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    status = WdfIoTargetCreate(Device, &objAttrs, &ctx->SpmiIoTarget);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(
        &openParams,
        &spmiName,
        GENERIC_READ | GENERIC_WRITE
        );
    openParams.ShareAccess = FILE_SHARE_READ | FILE_SHARE_WRITE;

    status = WdfIoTargetOpen(ctx->SpmiIoTarget, &openParams);
    if (!NT_SUCCESS(status)) {
        WdfObjectDelete(ctx->SpmiIoTarget);
        ctx->SpmiIoTarget = NULL;
        return status;
    }

    RtlZeroMemory(&ctx->Spmi, sizeof(ctx->Spmi));
    status = WdfIoTargetQueryForInterface(
        ctx->SpmiIoTarget,
        &GUID_SPMI_INTERFACE,
        (PINTERFACE)&ctx->Spmi,
        sizeof(SPMI_INTERFACE),
        1,
        NULL
        );
    if (!NT_SUCCESS(status)) {
        WdfIoTargetClose(ctx->SpmiIoTarget);
        WdfObjectDelete(ctx->SpmiIoTarget);
        ctx->SpmiIoTarget = NULL;
        return status;
    }

    // Silence stale latches left by bootloader before GpioClx attaches IRQ 0xD7.
    PmicGpioSilencePeripheral(ctx, PM6125_PON_BASE);
    for (UINT16 gpio = 1; gpio <= PM6125_GPIO_COUNT; gpio++) {
        PmicGpioSilencePeripheral(ctx, PM6125_GPIO_PERIPH(gpio));
    }

    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS
PMICGPIOReleaseController(
    WDFDEVICE Device,
    PVOID Context
    )
{
    PPMICGPIO_DEVICE_CONTEXT ctx = (PPMICGPIO_DEVICE_CONTEXT)Context;

    UNREFERENCED_PARAMETER(Device);

    if (ctx->Spmi.Interface.InterfaceDereference != NULL) {
        ctx->Spmi.Interface.InterfaceDereference(ctx->Spmi.Interface.Context);
    }
    RtlZeroMemory(&ctx->Spmi, sizeof(ctx->Spmi));

    if (ctx->SpmiIoTarget != NULL) {
        WdfIoTargetClose(ctx->SpmiIoTarget);
        WdfObjectDelete(ctx->SpmiIoTarget);
        ctx->SpmiIoTarget = NULL;
    }

    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS
PMICGPIOQueryControllerBasicInformation(
    PVOID Context,
    PCLIENT_CONTROLLER_BASIC_INFORMATION Information
    )
{
    UNREFERENCED_PARAMETER(Context);

    RtlZeroMemory(Information, sizeof(*Information));
    Information->Version = GPIO_CONTROLLER_BASIC_INFORMATION_VERSION;
    Information->Size = sizeof(*Information);
    Information->TotalPins = PMIC_GPIO_TOTAL_PINS;
    Information->NumberOfPinsPerBank = PMIC_GPIO_PINS_PER_BANK;

    Information->Flags.MemoryMappedController = FALSE;
    Information->Flags.EmulateDebouncing = FALSE;
    Information->Flags.EmulateActiveBoth = FALSE;

    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS
PMICGPIOStartController(
    PVOID Context,
    BOOLEAN RestoreContext,
    WDF_POWER_DEVICE_STATE PreviousPowerState
    )
{
    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(RestoreContext);
    UNREFERENCED_PARAMETER(PreviousPowerState);

    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS
PMICGPIOStopController(
    PVOID Context,
    BOOLEAN SaveContext,
    WDF_POWER_DEVICE_STATE TargetState
    )
{
    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(SaveContext);
    UNREFERENCED_PARAMETER(TargetState);

    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS
PMICGPIOConnectIoPins(
    PVOID Context,
    PGPIO_CONNECT_IO_PINS_PARAMETERS ConnectParameters
    )
{
    PPMICGPIO_DEVICE_CONTEXT ctx = (PPMICGPIO_DEVICE_CONTEXT)Context;
    NTSTATUS status;

    for (ULONG i = 0; i < ConnectParameters->PinCount; i++) {
        PIN_NUMBER pin = ConnectParameters->PinNumberTable[i] + ConnectParameters->BankId * PMIC_GPIO_PINS_PER_BANK;

        if (pin > PIN_PMIC_GPIO_BASE && pin <= (PIN_PMIC_GPIO_BASE + PM6125_GPIO_COUNT)) {
            UINT16 gpioNum = (UINT16)(pin - PIN_PMIC_GPIO_BASE);

            if (ConnectParameters->ConnectMode == ConnectModeInput) {
                status = PmicGpioConfigureInputPin(ctx, gpioNum, ConnectParameters->PullConfiguration);
                if (!NT_SUCCESS(status)) {
                    return status;
                }
            }
        }
    }

    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS
PMICGPIODisconnectIoPins(
    PVOID Context,
    PGPIO_DISCONNECT_IO_PINS_PARAMETERS DisconnectParameters
    )
{
    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(DisconnectParameters);

    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS
PMICGPIOReadGpioPins(
    PVOID Context,
    PGPIO_READ_PINS_PARAMETERS ReadParameters
    )
{
    PPMICGPIO_DEVICE_CONTEXT ctx = (PPMICGPIO_DEVICE_CONTEXT)Context;
    PUCHAR buf = (PUCHAR)ReadParameters->Buffer;

    RtlZeroMemory(buf, (ReadParameters->PinCount + 7) / 8);

    for (ULONG i = 0; i < ReadParameters->PinCount; i++) {
        PIN_NUMBER pin = ReadParameters->PinNumberTable[i] + ReadParameters->BankId * PMIC_GPIO_PINS_PER_BANK;
        UINT16 base;
        UINT8 bitMask;
        BOOLEAN isPon;
        UINT8 slot;
        BOOLEAN level = FALSE;

        if (!PmicGpioMapPin(pin, &base, &bitMask, &isPon, &slot)) {
            continue;
        }

        NTSTATUS status = PmicGpioReadPinLevel(ctx, base, bitMask, isPon, &level);
        if (!NT_SUCCESS(status)) {
            return status;
        }

        if (level) {
            buf[i >> 3] |= (UCHAR)(1U << (i & 7));
        }
    }

    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS
PMICGPIOWriteGpioPins(
    PVOID Context,
    PGPIO_WRITE_PINS_PARAMETERS WriteParameters
    )
{
    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(WriteParameters);

    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS
PMICGPIOEnableInterrupt(
    PVOID Context,
    PGPIO_ENABLE_INTERRUPT_PARAMETERS EnableParameters
    )
{
    PPMICGPIO_DEVICE_CONTEXT ctx = (PPMICGPIO_DEVICE_CONTEXT)Context;
    PVOID spmiCtx = ctx->Spmi.Interface.Context;
    PIN_NUMBER pin = EnableParameters->PinNumber + EnableParameters->BankId * PMIC_GPIO_PINS_PER_BANK;
    UINT16 base;
    UINT8 bitMask;
    BOOLEAN isPon;
    UINT8 slot;
    BOOLEAN activeBoth;
    BOOLEAN level = FALSE;
    NTSTATUS status;

    if (!PmicGpioMapPin(pin, &base, &bitMask, &isPon, &slot)) {
        return STATUS_INVALID_PARAMETER;
    }

    if (!isPon) {
        status = PmicGpioConfigureInputPin(
            ctx,
            (UINT16)(pin - PIN_PMIC_GPIO_BASE),
            EnableParameters->PullConfiguration
            );
        if (!NT_SUCCESS(status)) {
            return status;
        }
    }

    activeBoth = PmicGpioIsActiveBoth(EnableParameters->Polarity);

    WdfWaitLockAcquire(ctx->ConfigLock, NULL);

    if (activeBoth) {
        status = PmicGpioReadPinLevel(ctx, base, bitMask, isPon, &level);
        if (!NT_SUCCESS(status)) {
            goto Exit;
        }
        ctx->PinStates[slot].ActiveBoth = TRUE;
        ctx->PinStates[slot].LastLevel = level;
        status = PmicGpioArmLevelPin(ctx, base, bitMask, level, FALSE);
    } else {
        ctx->PinStates[slot].ActiveBoth = FALSE;
        ctx->PinStates[slot].LastLevel = FALSE;
        status = PmicGpioConfigureInterrupt(
            ctx,
            base,
            bitMask,
            EnableParameters->InterruptMode,
            EnableParameters->Polarity,
            FALSE
            );
    }
    if (!NT_SUCCESS(status)) {
        ctx->PinStates[slot].ActiveBoth = FALSE;
        ctx->PinStates[slot].LastLevel = FALSE;
        goto Exit;
    }

    if (isPon) {
        ctx->PonEnabledMask |= bitMask;
    } else {
        ctx->GpioEnabledMask |= (UINT16)(1U << (pin - PIN_PMIC_GPIO_BASE));
    }

    status = ctx->Spmi.Write(spmiCtx, PM6125_SID_PRIMARY, (UINT16)(base + PMIC_INT_EN_SET), &bitMask, 1);
    if (!NT_SUCCESS(status)) {
        goto Rollback;
    }

    status = ctx->Spmi.SetInterruptEnabled(spmiCtx, PM6125_SID_PRIMARY, base, TRUE);
    if (!NT_SUCCESS(status)) {
        ctx->Spmi.Write(spmiCtx, PM6125_SID_PRIMARY, (UINT16)(base + PMIC_INT_EN_CLR), &bitMask, 1);
        goto Rollback;
    }

Exit:
    WdfWaitLockRelease(ctx->ConfigLock);
    return status;

Rollback:
    if (isPon) {
        ctx->PonEnabledMask &= (UINT8)~bitMask;
    } else {
        ctx->GpioEnabledMask &= (UINT16)~(1U << (pin - PIN_PMIC_GPIO_BASE));
    }
    ctx->PinStates[slot].ActiveBoth = FALSE;
    ctx->PinStates[slot].LastLevel = FALSE;
    goto Exit;
}

_Use_decl_annotations_
NTSTATUS
PMICGPIODisableInterrupt(
    PVOID Context,
    PGPIO_DISABLE_INTERRUPT_PARAMETERS DisableParameters
    )
{
    PPMICGPIO_DEVICE_CONTEXT ctx = (PPMICGPIO_DEVICE_CONTEXT)Context;
    PVOID spmiCtx = ctx->Spmi.Interface.Context;
    PIN_NUMBER pin = DisableParameters->PinNumber + DisableParameters->BankId * PMIC_GPIO_PINS_PER_BANK;
    UINT16 base;
    UINT8 bitMask;
    BOOLEAN isPon;
    UINT8 slot;
    BOOLEAN disablePic = TRUE;
    NTSTATUS status;

    if (!PmicGpioMapPin(pin, &base, &bitMask, &isPon, &slot)) {
        return STATUS_INVALID_PARAMETER;
    }

    WdfWaitLockAcquire(ctx->ConfigLock, NULL);

    status = ctx->Spmi.Write(spmiCtx, PM6125_SID_PRIMARY, (UINT16)(base + PMIC_INT_EN_CLR), &bitMask, 1);
    if (NT_SUCCESS(status)) {
        ctx->PinStates[slot].ActiveBoth = FALSE;
        ctx->PinStates[slot].LastLevel = FALSE;
        if (isPon) {
            ctx->PonEnabledMask &= (UINT8)~bitMask;
            disablePic = (ctx->PonEnabledMask == 0);
        } else {
            ctx->GpioEnabledMask &= (UINT16)~(1U << (pin - PIN_PMIC_GPIO_BASE));
        }

        if (disablePic) {
            status = ctx->Spmi.SetInterruptEnabled(spmiCtx, PM6125_SID_PRIMARY, base, FALSE);
        }
    }

    WdfWaitLockRelease(ctx->ConfigLock);
    return status;
}

_Use_decl_annotations_
NTSTATUS
PMICGPIOReconfigureInterrupt(
    PVOID Context,
    PGPIO_RECONFIGURE_INTERRUPTS_PARAMETERS ReconfigureParameters
    )
{
    PPMICGPIO_DEVICE_CONTEXT ctx = (PPMICGPIO_DEVICE_CONTEXT)Context;
    PIN_NUMBER pin = ReconfigureParameters->PinNumber + ReconfigureParameters->BankId * PMIC_GPIO_PINS_PER_BANK;
    UINT16 base;
    UINT8 bitMask;
    BOOLEAN isPon;
    UINT8 slot;
    BOOLEAN activeBoth;
    BOOLEAN level = FALSE;
    NTSTATUS status;

    if (!PmicGpioMapPin(pin, &base, &bitMask, &isPon, &slot)) {
        return STATUS_INVALID_PARAMETER;
    }

    activeBoth = PmicGpioIsActiveBoth(ReconfigureParameters->Polarity);

    WdfWaitLockAcquire(ctx->ConfigLock, NULL);

    if (activeBoth) {
        status = PmicGpioReadPinLevel(ctx, base, bitMask, isPon, &level);
        if (NT_SUCCESS(status)) {
            ctx->PinStates[slot].ActiveBoth = TRUE;
            ctx->PinStates[slot].LastLevel = level;
            status = PmicGpioArmLevelPin(ctx, base, bitMask, level, TRUE);
        }
    } else {
        ctx->PinStates[slot].ActiveBoth = FALSE;
        ctx->PinStates[slot].LastLevel = FALSE;
        status = PmicGpioConfigureInterrupt(
            ctx,
            base,
            bitMask,
            ReconfigureParameters->InterruptMode,
            ReconfigureParameters->Polarity,
            TRUE
            );
    }

    WdfWaitLockRelease(ctx->ConfigLock);
    return status;
}

_Use_decl_annotations_
NTSTATUS
PMICGPIOMaskInterrupts(
    PVOID Context,
    PGPIO_MASK_INTERRUPT_PARAMETERS MaskParameters
    )
{
    PPMICGPIO_DEVICE_CONTEXT ctx = (PPMICGPIO_DEVICE_CONTEXT)Context;
    PVOID spmiCtx = ctx->Spmi.Interface.Context;
    ULONG64 mask = MaskParameters->PinMask;
    NTSTATUS status = STATUS_SUCCESS;

    MaskParameters->FailedMask = 0;

    if (MaskParameters->BankId == 0) {
        UINT8 ponMask = 0;
        if (mask & (1ULL << PIN_POWER_KEY)) {
            ponMask |= PON_KPDPWR_BIT;
        }
        if (mask & (1ULL << PIN_VOLUME_DOWN)) {
            ponMask |= PON_RESIN_BIT;
        }
        if (ponMask != 0) {
            status = ctx->Spmi.Write(spmiCtx, PM6125_SID_PRIMARY, PM6125_PON_BASE + PMIC_INT_EN_CLR, &ponMask, 1);
            if (!NT_SUCCESS(status)) {
                MaskParameters->FailedMask = mask & ((1ULL << PIN_POWER_KEY) | (1ULL << PIN_VOLUME_DOWN));
            }
        }
    } else if (MaskParameters->BankId == PIN_PMIC_GPIO_BANK) {
        for (UINT16 gpio = 1; gpio <= PM6125_GPIO_COUNT; gpio++) {
            if ((mask & (1ULL << gpio)) != 0) {
                UINT8 val = PMIC_GPIO_INT_BIT;
                UINT16 base = PM6125_GPIO_PERIPH(gpio);
                NTSTATUS s = ctx->Spmi.Write(spmiCtx, PM6125_SID_PRIMARY, (UINT16)(base + PMIC_INT_EN_CLR), &val, 1);
                if (!NT_SUCCESS(s)) {
                    MaskParameters->FailedMask |= (1ULL << gpio);
                    status = s;
                }
            }
        }
    }

    return status;
}

_Use_decl_annotations_
NTSTATUS
PMICGPIOUnmaskInterrupt(
    PVOID Context,
    PGPIO_ENABLE_INTERRUPT_PARAMETERS UnmaskParameters
    )
{
    PPMICGPIO_DEVICE_CONTEXT ctx = (PPMICGPIO_DEVICE_CONTEXT)Context;
    PVOID spmiCtx = ctx->Spmi.Interface.Context;
    PIN_NUMBER pin = UnmaskParameters->PinNumber + UnmaskParameters->BankId * PMIC_GPIO_PINS_PER_BANK;
    UINT16 base;
    UINT8 bitMask;
    BOOLEAN isPon;
    UINT8 slot;

    if (!PmicGpioMapPin(pin, &base, &bitMask, &isPon, &slot)) {
        return STATUS_INVALID_PARAMETER;
    }

    return ctx->Spmi.Write(spmiCtx, PM6125_SID_PRIMARY, (UINT16)(base + PMIC_INT_EN_SET), &bitMask, 1);
}

_Use_decl_annotations_
NTSTATUS
PMICGPIOQueryActiveInterrupts(
    PVOID Context,
    PGPIO_QUERY_ACTIVE_INTERRUPTS_PARAMETERS QueryActiveParameters
    )
{
    PPMICGPIO_DEVICE_CONTEXT ctx = (PPMICGPIO_DEVICE_CONTEXT)Context;
    PVOID spmiCtx = ctx->Spmi.Interface.Context;
    NTSTATUS status = STATUS_SUCCESS;

    QueryActiveParameters->ActiveMask = 0;

    WdfWaitLockAcquire(ctx->ConfigLock, NULL);

    if (QueryActiveParameters->BankId == 0) {
        UINT8 latched = 0;
        UINT8 enabledMask = (UINT8)(ctx->PonEnabledMask & (PON_KPDPWR_BIT | PON_RESIN_BIT));
        UINT8 clearMask;
        BOOLEAN active = FALSE;
        BOOLEAN shouldClear = FALSE;

        status = ctx->Spmi.Read(spmiCtx, PM6125_SID_PRIMARY, PM6125_PON_BASE + PMIC_INT_LATCHED_STS, &latched, 1);
        if (!NT_SUCCESS(status)) {
            goto Exit;
        }

        clearMask = (UINT8)(latched & ~enabledMask);

        if ((enabledMask & PON_KPDPWR_BIT) != 0) {
            status = PmicGpioProcessActivePin(ctx, PM6125_PON_BASE, PON_KPDPWR_BIT, TRUE, 0, latched, &active, &shouldClear);
            if (!NT_SUCCESS(status)) {
                goto Exit;
            }
            if (active) {
                QueryActiveParameters->ActiveMask |= (1ULL << PIN_POWER_KEY);
            } else if (shouldClear) {
                clearMask |= PON_KPDPWR_BIT;
            }
        }

        if ((enabledMask & PON_RESIN_BIT) != 0) {
            status = PmicGpioProcessActivePin(ctx, PM6125_PON_BASE, PON_RESIN_BIT, TRUE, 1, latched, &active, &shouldClear);
            if (!NT_SUCCESS(status)) {
                goto Exit;
            }
            if (active) {
                QueryActiveParameters->ActiveMask |= (1ULL << PIN_VOLUME_DOWN);
            } else if (shouldClear) {
                clearMask |= PON_RESIN_BIT;
            }
        }

        if (clearMask != 0) {
            PmicGpioClearPinInterrupt(ctx, PM6125_PON_BASE, clearMask);
        }
    } else if (QueryActiveParameters->BankId == PIN_PMIC_GPIO_BANK) {
        UINT16 enabledMask = ctx->GpioEnabledMask;

        for (UINT16 gpio = 1; gpio <= PM6125_GPIO_COUNT; gpio++) {
            if ((enabledMask & (1U << gpio)) != 0) {
                UINT8 latched = 0;
                UINT16 base = PM6125_GPIO_PERIPH(gpio);
                BOOLEAN active = FALSE;
                BOOLEAN shouldClear = FALSE;
                UINT8 clearMask;

                status = ctx->Spmi.Read(spmiCtx, PM6125_SID_PRIMARY, (UINT16)(base + PMIC_INT_LATCHED_STS), &latched, 1);
                if (!NT_SUCCESS(status)) {
                    goto Exit;
                }

                status = PmicGpioProcessActivePin(
                    ctx,
                    base,
                    PMIC_GPIO_INT_BIT,
                    FALSE,
                    (UINT8)(1 + gpio),
                    latched,
                    &active,
                    &shouldClear
                    );
                if (!NT_SUCCESS(status)) {
                    goto Exit;
                }

                if (active) {
                    QueryActiveParameters->ActiveMask |= (1ULL << gpio);
                }

                clearMask = (UINT8)((latched & ~PMIC_GPIO_INT_BIT) | (shouldClear ? PMIC_GPIO_INT_BIT : 0));
                if (clearMask != 0) {
                    PmicGpioClearPinInterrupt(ctx, base, clearMask);
                }
            }
        }
    }

Exit:
    WdfWaitLockRelease(ctx->ConfigLock);
    return status;
}

_Use_decl_annotations_
NTSTATUS
PMICGPIOClearActiveInterrupts(
    PVOID Context,
    PGPIO_CLEAR_ACTIVE_INTERRUPTS_PARAMETERS ClearParameters
    )
{
    PPMICGPIO_DEVICE_CONTEXT ctx = (PPMICGPIO_DEVICE_CONTEXT)Context;
    ULONG64 mask = ClearParameters->ClearActiveMask;
    NTSTATUS status = STATUS_SUCCESS;

    WdfWaitLockAcquire(ctx->ConfigLock, NULL);

    if (ClearParameters->BankId == 0) {
        if ((mask & (1ULL << PIN_POWER_KEY)) != 0) {
            status = PmicGpioAcknowledgePin(ctx, PIN_POWER_KEY);
            if (!NT_SUCCESS(status)) {
                goto Exit;
            }
        }

        if ((mask & (1ULL << PIN_VOLUME_DOWN)) != 0) {
            status = PmicGpioAcknowledgePin(ctx, PIN_VOLUME_DOWN);
            if (!NT_SUCCESS(status)) {
                goto Exit;
            }
        }
    } else if (ClearParameters->BankId == PIN_PMIC_GPIO_BANK) {
        for (UINT16 gpio = 1; gpio <= PM6125_GPIO_COUNT; gpio++) {
            if ((mask & (1ULL << gpio)) != 0) {
                status = PmicGpioAcknowledgePin(ctx, PIN_PMIC_GPIO_BASE + gpio);
                if (!NT_SUCCESS(status)) {
                    goto Exit;
                }
            }
        }
    }

Exit:
    WdfWaitLockRelease(ctx->ConfigLock);
    return status;
}
