// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2014, The Linux Foundation. All rights reserved.
 * Copyright (c) 2026 NORTCHOT
 * 
 * This driver is based on the driver from the Linux kernel
 * Source: https://github.com/torvalds/linux/blob/master/drivers/spmi/spmi-pmic-arb.c
 */
#include "Driver.h"
#include "Device.tmh"
#include <acpiioct.h>

#ifdef ALLOC_PRAGMA
#pragma alloc_text (PAGE, PMICCreateDevice)
#endif

static NTSTATUS
PmicParseAcpiConfig(
    _Inout_ PDEVICE_CONTEXT Context
    )
{
    ACPI_EVAL_INPUT_BUFFER inputBuffer;
    PACPI_EVAL_OUTPUT_BUFFER outputBuffer = NULL;
    WDF_MEMORY_DESCRIPTOR inputDesc;
    WDF_MEMORY_DESCRIPTOR outputDesc;
    PACPI_METHOD_ARGUMENT pkgArg;
    PACPI_METHOD_ARGUMENT dataArg;
    ULONG_PTR bytesReturned = 0;
    NTSTATUS status;
    const ULONG outputSize = 4096;

    RtlZeroMemory(&inputBuffer, sizeof(inputBuffer));
    inputBuffer.Signature = ACPI_EVAL_INPUT_BUFFER_SIGNATURE;
    RtlCopyMemory(inputBuffer.MethodName, "PMCF", 4);
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&inputDesc, &inputBuffer, sizeof(inputBuffer));

    outputBuffer = (PACPI_EVAL_OUTPUT_BUFFER)ExAllocatePool2(POOL_FLAG_PAGED, outputSize, PMIC_POOL_TAG);
    if (outputBuffer == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&outputDesc, outputBuffer, outputSize);

    status = WdfIoTargetSendIoctlSynchronously(
        WdfDeviceGetIoTarget(Context->Device),
        NULL,
        IOCTL_ACPI_EVAL_METHOD,
        &inputDesc,
        &outputDesc,
        NULL,
        &bytesReturned
        );
    if (!NT_SUCCESS(status)) {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "ACPI PMCF eval failed %!STATUS!", status);
        goto Exit;
    }

    if (outputBuffer->Signature != ACPI_EVAL_OUTPUT_BUFFER_SIGNATURE ||
        outputBuffer->Count == 0 ||
        outputBuffer->Argument[0].Type != ACPI_METHOD_ARGUMENT_INTEGER) {
        status = STATUS_ACPI_INVALID_DATA;
        goto Exit;
    }

    Context->PmicCount = outputBuffer->Argument[0].Argument;
    if (Context->PmicCount > MAX_PMIC_NUMBER) {
        Context->PmicCount = 0;
        status = STATUS_ACPI_INVALID_DATA;
        goto Exit;
    }

    pkgArg = ACPI_METHOD_NEXT_ARGUMENT(&outputBuffer->Argument[0]);
    for (UINT32 i = 0; i < Context->PmicCount; i++) {
        if (pkgArg->Type != ACPI_METHOD_ARGUMENT_PACKAGE || pkgArg->DataLength == 0) {
            status = STATUS_ACPI_INVALID_DATA;
            goto Exit;
        }

        Context->PmicList[i].Index = i;
        dataArg = (PACPI_METHOD_ARGUMENT)pkgArg->Data;

        for (UINT8 j = 0; j < 2; j++) {
            if (dataArg->Type != ACPI_METHOD_ARGUMENT_INTEGER) {
                status = STATUS_ACPI_INVALID_DATA;
                goto Exit;
            }
            Context->PmicList[i].SlaveId[j] = (UINT8)dataArg->Argument;
            dataArg = ACPI_METHOD_NEXT_ARGUMENT(dataArg);
        }

        pkgArg = ACPI_METHOD_NEXT_ARGUMENT(pkgArg);
    }

    status = STATUS_SUCCESS;

Exit:
    if (outputBuffer != NULL) {
        ExFreePoolWithTag(outputBuffer, PMIC_POOL_TAG);
    }

    return status;
}

static NTSTATUS
PmicConnectSpmi(
    _Inout_ PDEVICE_CONTEXT Context
    )
{
    WDF_OBJECT_ATTRIBUTES objAttrs;
    WDF_IO_TARGET_OPEN_PARAMS openParams;
    DECLARE_CONST_UNICODE_STRING(spmiName, SPMI_SYMBOLIC_NAME_STRING);
    NTSTATUS status;

    WDF_OBJECT_ATTRIBUTES_INIT(&objAttrs);
    objAttrs.ParentObject = Context->Device;

    status = WdfIoTargetCreate(Context->Device, &objAttrs, &Context->SpmiIoTarget);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(
        &openParams,
        &spmiName,
        GENERIC_READ | GENERIC_WRITE
        );
    openParams.ShareAccess = FILE_SHARE_READ | FILE_SHARE_WRITE;

    status = WdfIoTargetOpen(Context->SpmiIoTarget, &openParams);
    if (!NT_SUCCESS(status)) {
        WdfObjectDelete(Context->SpmiIoTarget);
        Context->SpmiIoTarget = NULL;
        return status;
    }

    RtlZeroMemory(&Context->Spmi, sizeof(Context->Spmi));
    status = WdfIoTargetQueryForInterface(
        Context->SpmiIoTarget,
        &GUID_SPMI_INTERFACE,
        (PINTERFACE)&Context->Spmi,
        sizeof(SPMI_INTERFACE),
        1,
        NULL
        );
    if (!NT_SUCCESS(status)) {
        WdfIoTargetClose(Context->SpmiIoTarget);
        WdfObjectDelete(Context->SpmiIoTarget);
        Context->SpmiIoTarget = NULL;
        return status;
    }

    return STATUS_SUCCESS;
}

NTSTATUS
PMICPrepareHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesRaw,
    _In_ WDFCMRESLIST ResourcesTranslated
    )
{
    PDEVICE_CONTEXT deviceContext = DeviceGetContext(Device);
    NTSTATUS status;

    UNREFERENCED_PARAMETER(ResourcesRaw);
    UNREFERENCED_PARAMETER(ResourcesTranslated);

    status = PmicConnectSpmi(deviceContext);
    if (!NT_SUCCESS(status)) {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "PmicConnectSpmi failed %!STATUS!", status);
        return status;
    }

    status = PmicParseAcpiConfig(deviceContext);
    if (!NT_SUCCESS(status)) {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "PmicParseAcpiConfig failed %!STATUS!", status);
        return status;
    }

    for (UINT32 i = 0; i < deviceContext->PmicCount; i++) {
        PPMIC_INFO pmic = &deviceContext->PmicList[i];

        if (pmic->SlaveId[0] == 0x10 && pmic->SlaveId[1] == 0x10) {
            continue;
        }

        status = deviceContext->Spmi.Read(
            deviceContext->Spmi.Interface.Context,
            pmic->SlaveId[0],
            PMIC_REVID_BASE,
            pmic->RevId,
            PMIC_REVID_BYTES
            );
        if (!NT_SUCCESS(status)) {
            TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "REVID read failed sid=0x%02X %!STATUS!", pmic->SlaveId[0], status);
            return status;
        }

        TraceEvents(
            TRACE_LEVEL_INFORMATION,
            TRACE_DEVICE,
            "PMIC[%u] sid=(0x%02X,0x%02X) rev=%u.%u type=0x%02X subtype=0x%02X",
            pmic->Index,
            pmic->SlaveId[0],
            pmic->SlaveId[1],
            pmic->RevId[3],
            pmic->RevId[2],
            pmic->RevId[4],
            pmic->RevId[5]
            );
    }

    return STATUS_SUCCESS;
}

NTSTATUS
PMICReleaseHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesTranslated
    )
{
    PDEVICE_CONTEXT deviceContext = DeviceGetContext(Device);

    UNREFERENCED_PARAMETER(ResourcesTranslated);

    if (deviceContext->Spmi.Interface.InterfaceDereference != NULL) {
        deviceContext->Spmi.Interface.InterfaceDereference(deviceContext->Spmi.Interface.Context);
    }
    RtlZeroMemory(&deviceContext->Spmi, sizeof(deviceContext->Spmi));

    if (deviceContext->SpmiIoTarget != NULL) {
        WdfIoTargetClose(deviceContext->SpmiIoTarget);
        WdfObjectDelete(deviceContext->SpmiIoTarget);
        deviceContext->SpmiIoTarget = NULL;
    }

    return STATUS_SUCCESS;
}

NTSTATUS
PMICCreateDevice(
    _Inout_ PWDFDEVICE_INIT DeviceInit
    )
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnpCallbacks;
    WDF_OBJECT_ATTRIBUTES deviceAttributes;
    PDEVICE_CONTEXT deviceContext;
    WDFDEVICE device;
    NTSTATUS status;

    PAGED_CODE();

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnpCallbacks);
    pnpCallbacks.EvtDevicePrepareHardware = PMICPrepareHardware;
    pnpCallbacks.EvtDeviceReleaseHardware = PMICReleaseHardware;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnpCallbacks);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&deviceAttributes, DEVICE_CONTEXT);

    status = WdfDeviceCreate(&DeviceInit, &deviceAttributes, &device);
    if (!NT_SUCCESS(status)) {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "WdfDeviceCreate failed %!STATUS!", status);
        return status;
    }

    deviceContext = DeviceGetContext(device);
    deviceContext->Device = device;

    return STATUS_SUCCESS;
}
