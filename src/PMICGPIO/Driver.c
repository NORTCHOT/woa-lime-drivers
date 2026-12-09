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
    _Out_ PBOOLEAN IsPon
    )
{
    if (PinNumber == PIN_POWER_KEY) {
        *PeriphBase = PM6125_PON_BASE;
        *BitMask = PON_KPDPWR_BIT;
        *IsPon = TRUE;
        return TRUE;
    }

    if (PinNumber == PIN_VOLUME_DOWN) {
        *PeriphBase = PM6125_PON_BASE;
        *BitMask = PON_RESIN_BIT;
        *IsPon = TRUE;
        return TRUE;
    }

    if (PinNumber > PIN_PMIC_GPIO_BASE && PinNumber <= (PIN_PMIC_GPIO_BASE + PM6125_GPIO_COUNT)) {
        UINT16 gpioNum = (UINT16)(PinNumber - PIN_PMIC_GPIO_BASE);
        *PeriphBase = PM6125_GPIO_PERIPH(gpioNum);
        *BitMask = PMIC_GPIO_INT_BIT;
        *IsPon = FALSE;
        return TRUE;
    }

    return FALSE;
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
    Ctx->Spmi.Write(spmiCtx, PM6125_SID_PRIMARY, (UINT16)(PeriphBase + PMIC_INT_LATCHED_CLR), &allMask, 1);
    Ctx->Spmi.ClearInterrupt(spmiCtx, PM6125_SID_PRIMARY, PeriphBase, allMask);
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
    BOOLEAN activeBoth;
    NTSTATUS status;

    activeBoth = (Polarity == InterruptActiveBoth ||
                  Polarity == InterruptActiveBothTriggerLow ||
                  Polarity == InterruptActiveBothTriggerHigh);

    WdfWaitLockAcquire(Ctx->ConfigLock, NULL);

    if (MaskDuringChange) {
        status = Ctx->Spmi.Read(spmiCtx, PM6125_SID_PRIMARY, (UINT16)(PeriphBase + PMIC_INT_EN_SET), &enSet, 1);
        if (!NT_SUCCESS(status)) {
            goto Exit;
        }
        wasEnabled = ((enSet & BitMask) != 0);
        if (wasEnabled) {
            status = Ctx->Spmi.Write(spmiCtx, PM6125_SID_PRIMARY, (UINT16)(PeriphBase + PMIC_INT_EN_CLR), &BitMask, 1);
            if (!NT_SUCCESS(status)) {
                goto Exit;
            }
        }
    }

    status = Ctx->Spmi.Read(spmiCtx, PM6125_SID_PRIMARY, (UINT16)(PeriphBase + PMIC_INT_SET_TYPE), &setType, 1);
    if (!NT_SUCCESS(status)) {
        goto Exit;
    }

    status = Ctx->Spmi.Read(spmiCtx, PM6125_SID_PRIMARY, (UINT16)(PeriphBase + PMIC_INT_POL_HIGH), &polHigh, 1);
    if (!NT_SUCCESS(status)) {
        goto Exit;
    }

    status = Ctx->Spmi.Read(spmiCtx, PM6125_SID_PRIMARY, (UINT16)(PeriphBase + PMIC_INT_POL_LOW), &polLow, 1);
    if (!NT_SUCCESS(status)) {
        goto Exit;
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
        goto Exit;
    }

    if (!activeBoth && Polarity == InterruptActiveHigh) {
        status = Ctx->Spmi.Write(spmiCtx, PM6125_SID_PRIMARY, (UINT16)(PeriphBase + PMIC_INT_POL_LOW), &polLow, 1);
        if (!NT_SUCCESS(status)) {
            goto Exit;
        }
        status = Ctx->Spmi.Write(spmiCtx, PM6125_SID_PRIMARY, (UINT16)(PeriphBase + PMIC_INT_POL_HIGH), &polHigh, 1);
    } else {
        status = Ctx->Spmi.Write(spmiCtx, PM6125_SID_PRIMARY, (UINT16)(PeriphBase + PMIC_INT_POL_HIGH), &polHigh, 1);
        if (!NT_SUCCESS(status)) {
            goto Exit;
        }
        status = Ctx->Spmi.Write(spmiCtx, PM6125_SID_PRIMARY, (UINT16)(PeriphBase + PMIC_INT_POL_LOW), &polLow, 1);
    }
    if (!NT_SUCCESS(status)) {
        goto Exit;
    }

    status = Ctx->Spmi.Write(spmiCtx, PM6125_SID_PRIMARY, (UINT16)(PeriphBase + PMIC_INT_LATCHED_CLR), &BitMask, 1);
    if (!NT_SUCCESS(status)) {
        goto Exit;
    }

    status = Ctx->Spmi.ClearInterrupt(spmiCtx, PM6125_SID_PRIMARY, PeriphBase, BitMask);
    if (!NT_SUCCESS(status)) {
        goto Exit;
    }

    if (wasEnabled) {
        status = Ctx->Spmi.Write(spmiCtx, PM6125_SID_PRIMARY, (UINT16)(PeriphBase + PMIC_INT_EN_SET), &BitMask, 1);
    }

Exit:
    WdfWaitLockRelease(Ctx->ConfigLock);
    return status;
}

static NTSTATUS
PmicGpioArmPowerKey(
    _In_ PPMICGPIO_DEVICE_CONTEXT Ctx,
    _In_ BOOLEAN Pressed
    )
{
    return PmicGpioConfigureInterrupt(
        Ctx,
        PM6125_PON_BASE,
        PON_KPDPWR_BIT,
        LevelSensitive,
        Pressed ? InterruptActiveLow : InterruptActiveHigh,
        FALSE
        );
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
    packet.CLIENT_ControllerSpecificFunction = PMICGPIOControllerSpecificFunction;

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
    ctx->PowerKeyDebounce = 0;
    ctx->PowerKeyState = FALSE;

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
    Information->Flags.EmulateDebouncing = TRUE;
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
    PVOID spmiCtx = ctx->Spmi.Interface.Context;
    PUCHAR buf = (PUCHAR)ReadParameters->Buffer;
    NTSTATUS status;

    RtlZeroMemory(buf, (ReadParameters->PinCount + 7) / 8);

    for (ULONG i = 0; i < ReadParameters->PinCount; i++) {
        PIN_NUMBER pin = ReadParameters->PinNumberTable[i] + ReadParameters->BankId * PMIC_GPIO_PINS_PER_BANK;
        UINT8 val = 0;

        if (pin == PIN_POWER_KEY) {
            status = ctx->Spmi.Read(spmiCtx, PM6125_SID_PRIMARY, PM6125_PON_BASE + PMIC_INT_RT_STS, &val, 1);
            if (!NT_SUCCESS(status)) {
                return status;
            }
            ctx->PowerKeyState = ((val & PON_KPDPWR_BIT) != 0);
            if (ctx->PowerKeyState) {
                buf[i >> 3] |= (UCHAR)(1U << (i & 7));
            }
        } else if (pin == PIN_VOLUME_DOWN) {
            status = ctx->Spmi.Read(spmiCtx, PM6125_SID_PRIMARY, PM6125_PON_BASE + PMIC_INT_RT_STS, &val, 1);
            if (!NT_SUCCESS(status)) {
                return status;
            }
            if ((val & PON_RESIN_BIT) != 0) {
                buf[i >> 3] |= (UCHAR)(1U << (i & 7));
            }
        } else if (pin > PIN_PMIC_GPIO_BASE && pin <= (PIN_PMIC_GPIO_BASE + PM6125_GPIO_COUNT)) {
            UINT16 gpioNum = (UINT16)(pin - PIN_PMIC_GPIO_BASE);
            UINT16 base = PM6125_GPIO_PERIPH(gpioNum);

            status = ctx->Spmi.Read(spmiCtx, PM6125_SID_PRIMARY, (UINT16)(base + PMIC_GPIO_REG_STATUS), &val, 1);
            if (!NT_SUCCESS(status)) {
                return status;
            }
            if ((val & PMIC_GPIO_INT_BIT) != 0) {
                buf[i >> 3] |= (UCHAR)(1U << (i & 7));
            }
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
    NTSTATUS status;

    if (!PmicGpioMapPin(pin, &base, &bitMask, &isPon)) {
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

    if (pin == PIN_POWER_KEY) {
        UINT8 rtSts = 0;

        status = ctx->Spmi.Read(spmiCtx, PM6125_SID_PRIMARY, PM6125_PON_BASE + PMIC_INT_RT_STS, &rtSts, 1);
        if (!NT_SUCCESS(status)) {
            return status;
        }

        ctx->PowerKeyDebounce = EnableParameters->DebounceTimeout;
        ctx->PowerKeyState = ((rtSts & PON_KPDPWR_BIT) != 0);
        status = PmicGpioArmPowerKey(ctx, ctx->PowerKeyState);
    } else {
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
        return status;
    }

    status = ctx->Spmi.Write(spmiCtx, PM6125_SID_PRIMARY, (UINT16)(base + PMIC_INT_EN_SET), &bitMask, 1);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    status = ctx->Spmi.SetInterruptEnabled(spmiCtx, PM6125_SID_PRIMARY, base, TRUE);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WdfWaitLockAcquire(ctx->ConfigLock, NULL);
    if (isPon) {
        ctx->PonEnabledMask |= bitMask;
    } else {
        ctx->GpioEnabledMask |= (UINT16)(1U << (pin - PIN_PMIC_GPIO_BASE));
    }
    WdfWaitLockRelease(ctx->ConfigLock);

    return STATUS_SUCCESS;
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
    BOOLEAN disablePic = TRUE;
    NTSTATUS status;

    if (!PmicGpioMapPin(pin, &base, &bitMask, &isPon)) {
        return STATUS_INVALID_PARAMETER;
    }

    status = ctx->Spmi.Write(spmiCtx, PM6125_SID_PRIMARY, (UINT16)(base + PMIC_INT_EN_CLR), &bitMask, 1);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WdfWaitLockAcquire(ctx->ConfigLock, NULL);
    if (isPon) {
        ctx->PonEnabledMask &= (UINT8)~bitMask;
        disablePic = (ctx->PonEnabledMask == 0);
    } else {
        ctx->GpioEnabledMask &= (UINT16)~(1U << (pin - PIN_PMIC_GPIO_BASE));
    }
    WdfWaitLockRelease(ctx->ConfigLock);

    if (disablePic) {
        status = ctx->Spmi.SetInterruptEnabled(spmiCtx, PM6125_SID_PRIMARY, base, FALSE);
    }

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

    if (!PmicGpioMapPin(pin, &base, &bitMask, &isPon)) {
        return STATUS_INVALID_PARAMETER;
    }

    return PmicGpioConfigureInterrupt(
        ctx,
        base,
        bitMask,
        ReconfigureParameters->InterruptMode,
        ReconfigureParameters->Polarity,
        TRUE
        );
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

    if (!PmicGpioMapPin(pin, &base, &bitMask, &isPon)) {
        return STATUS_INVALID_PARAMETER;
    }

    if (pin == PIN_POWER_KEY && ctx->PowerKeyDebounce > 0) {
        NTSTATUS status = PmicGpioArmPowerKey(ctx, ctx->PowerKeyState);
        if (!NT_SUCCESS(status)) {
            return status;
        }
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
    NTSTATUS status;

    QueryActiveParameters->ActiveMask = 0;

    if (QueryActiveParameters->BankId == 0) {
        UINT8 latched = 0;
        UINT8 enabledMask = (UINT8)(ctx->PonEnabledMask & (PON_KPDPWR_BIT | PON_RESIN_BIT));
        UINT8 stray;

        status = ctx->Spmi.Read(spmiCtx, PM6125_SID_PRIMARY, PM6125_PON_BASE + PMIC_INT_LATCHED_STS, &latched, 1);
        if (!NT_SUCCESS(status)) {
            return status;
        }

        if ((latched & enabledMask & PON_KPDPWR_BIT) != 0) {
            QueryActiveParameters->ActiveMask |= (1ULL << PIN_POWER_KEY);
        }
        if ((latched & enabledMask & PON_RESIN_BIT) != 0) {
            QueryActiveParameters->ActiveMask |= (1ULL << PIN_VOLUME_DOWN);
        }

        stray = (UINT8)(latched & ~enabledMask);
        if (stray != 0) {
            ctx->Spmi.Write(spmiCtx, PM6125_SID_PRIMARY, PM6125_PON_BASE + PMIC_INT_LATCHED_CLR, &stray, 1);
            ctx->Spmi.ClearInterrupt(spmiCtx, PM6125_SID_PRIMARY, PM6125_PON_BASE, stray);
        }
    } else if (QueryActiveParameters->BankId == PIN_PMIC_GPIO_BANK) {
        UINT16 enabledMask = ctx->GpioEnabledMask;

        for (UINT16 gpio = 1; gpio <= PM6125_GPIO_COUNT; gpio++) {
            if ((enabledMask & (1U << gpio)) != 0) {
                UINT8 latched = 0;
                UINT16 base = PM6125_GPIO_PERIPH(gpio);
                status = ctx->Spmi.Read(spmiCtx, PM6125_SID_PRIMARY, (UINT16)(base + PMIC_INT_LATCHED_STS), &latched, 1);
                if (!NT_SUCCESS(status)) {
                    return status;
                }
                if ((latched & PMIC_GPIO_INT_BIT) != 0) {
                    QueryActiveParameters->ActiveMask |= (1ULL << gpio);
                }
            }
        }
    }

    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS
PMICGPIOClearActiveInterrupts(
    PVOID Context,
    PGPIO_CLEAR_ACTIVE_INTERRUPTS_PARAMETERS ClearParameters
    )
{
    PPMICGPIO_DEVICE_CONTEXT ctx = (PPMICGPIO_DEVICE_CONTEXT)Context;
    PVOID spmiCtx = ctx->Spmi.Interface.Context;
    ULONG64 mask = ClearParameters->ClearActiveMask;
    NTSTATUS status = STATUS_SUCCESS;

    if (ClearParameters->BankId == 0) {
        if ((mask & (1ULL << PIN_POWER_KEY)) != 0) {
            if (ctx->PowerKeyDebounce == 0) {
                ctx->PowerKeyState = !ctx->PowerKeyState;
                status = PmicGpioArmPowerKey(ctx, ctx->PowerKeyState);
            } else {
                UINT8 rtSts = 0;
                status = ctx->Spmi.Read(spmiCtx, PM6125_SID_PRIMARY, PM6125_PON_BASE + PMIC_INT_RT_STS, &rtSts, 1);
                if (NT_SUCCESS(status)) {
                    status = PmicGpioArmPowerKey(ctx, (rtSts & PON_KPDPWR_BIT) != 0);
                }
            }
            if (!NT_SUCCESS(status)) {
                return status;
            }
        }

        if ((mask & (1ULL << PIN_VOLUME_DOWN)) != 0) {
            UINT8 ponClr = PON_RESIN_BIT;
            status = ctx->Spmi.Write(spmiCtx, PM6125_SID_PRIMARY, PM6125_PON_BASE + PMIC_INT_LATCHED_CLR, &ponClr, 1);
            if (!NT_SUCCESS(status)) {
                return status;
            }
            status = ctx->Spmi.ClearInterrupt(spmiCtx, PM6125_SID_PRIMARY, PM6125_PON_BASE, ponClr);
        }
    } else if (ClearParameters->BankId == PIN_PMIC_GPIO_BANK) {
        for (UINT16 gpio = 1; gpio <= PM6125_GPIO_COUNT; gpio++) {
            if ((mask & (1ULL << gpio)) != 0) {
                UINT8 val = PMIC_GPIO_INT_BIT;
                UINT16 base = PM6125_GPIO_PERIPH(gpio);
                status = ctx->Spmi.Write(spmiCtx, PM6125_SID_PRIMARY, (UINT16)(base + PMIC_INT_LATCHED_CLR), &val, 1);
                if (!NT_SUCCESS(status)) {
                    return status;
                }
                status = ctx->Spmi.ClearInterrupt(spmiCtx, PM6125_SID_PRIMARY, base, PMIC_GPIO_INT_BIT);
                if (!NT_SUCCESS(status)) {
                    return status;
                }
            }
        }
    }

    return status;
}

_Use_decl_annotations_
NTSTATUS
PMICGPIOControllerSpecificFunction(
    PVOID Context,
    PGPIO_CLIENT_CONTROLLER_SPECIFIC_FUNCTION_PARAMETERS Parameters
    )
{
    UNREFERENCED_PARAMETER(Context);

    if (Parameters != NULL) {
        Parameters->BytesWritten = 0;
    }

    return STATUS_SUCCESS;
}
