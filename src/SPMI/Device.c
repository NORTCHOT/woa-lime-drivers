#include "Driver.h"
#include "Device.tmh"

#ifdef ALLOC_PRAGMA
#pragma alloc_text (PAGE, SPMICreateDevice)
#endif

static __inline ULONG
SpmiRead32(
    _In_ PUCHAR Base,
    _In_ ULONG Offset
    )
{
    return READ_REGISTER_NOFENCE_ULONG((volatile ULONG*)(Base + Offset));
}

static __inline VOID
SpmiWrite32(
    _In_ PUCHAR Base,
    _In_ ULONG Offset,
    _In_ ULONG Value
    )
{
    WRITE_REGISTER_NOFENCE_ULONG((volatile ULONG*)(Base + Offset), Value);
}

static NTSTATUS
SpmiResolveApidFromTable(
    _In_reads_(SPMI_MAX_PPID) const UINT16* Table,
    _In_ UINT8 Sid,
    _In_ UINT16 Addr,
    _Out_ PUINT16 Apid
    )
{
    UINT16 ppid;
    UINT16 entry;

    if (Sid >= SPMI_MAX_SLAVES) {
        return STATUS_INVALID_PARAMETER;
    }

    ppid = (UINT16)(((UINT16)Sid << 8) | (Addr >> 8));
    if (ppid >= SPMI_MAX_PPID) {
        return STATUS_INVALID_PARAMETER;
    }

    entry = Table[ppid];
    if ((entry & SPMI_APID_VALID) == 0) {
        return STATUS_NO_SUCH_DEVICE;
    }

    *Apid = (UINT16)(entry & ~SPMI_APID_VALID);
    return STATUS_SUCCESS;
}

static NTSTATUS
SpmiWaitForStatus(
    _In_ PUCHAR ChannelBase
    )
{
    ULONG statusReg = 0;

    for (ULONG i = 0; i < SPMI_POLL_TIMEOUT_US; i++) {
        statusReg = SpmiRead32(ChannelBase, SPMI_REG_STATUS);
        if (statusReg != 0) {
            break;
        }
        KeStallExecutionProcessor(1);
    }

    if ((statusReg & SPMI_STATUS_DONE) == 0) {
        return STATUS_IO_TIMEOUT;
    }

    if ((statusReg & SPMI_STATUS_DENIED) != 0) {
        return STATUS_ACCESS_DENIED;
    }

    if ((statusReg & SPMI_STATUS_ERROR_MASK) != 0) {
        return STATUS_IO_DEVICE_ERROR;
    }

    return STATUS_SUCCESS;
}

NTSTATUS
SPMIInterfaceWrite(
    _In_ PVOID Context,
    _In_ UINT8 Sid,
    _In_ UINT16 Addr,
    _In_reads_bytes_(DataLen) UINT8* Data,
    _In_ UINT8 DataLen
    )
{
    PDEVICE_CONTEXT deviceContext = (PDEVICE_CONTEXT)Context;
    NTSTATUS status;
    UINT16 apid;
    ULONG offset;
    ULONG temp;
    UINT8 firstLen;

    if (deviceContext == NULL || Data == NULL || DataLen == 0 || DataLen > SPMI_MAX_TRANS_BYTES) {
        return STATUS_INVALID_PARAMETER;
    }

    status = SpmiResolveApidFromTable(deviceContext->PpidToApid, Sid, Addr, &apid);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    if (deviceContext->ApidData[apid].WriteEe != SPMI_EE_APSS) {
        return STATUS_ACCESS_DENIED;
    }

    offset = (ULONG)apid * SPMI_CHN_CH_STRIDE;
    if (offset + SPMI_REG_WDATA1 + sizeof(ULONG) > deviceContext->ChnlsLength) {
        return STATUS_INVALID_PARAMETER;
    }

    WdfSpinLockAcquire(deviceContext->IoLock);

    firstLen = DataLen > 4 ? 4 : DataLen;
    temp = 0;
    RtlCopyMemory(&temp, Data, firstLen);
    SpmiWrite32(deviceContext->Chnls, offset + SPMI_REG_WDATA0, temp);

    if (DataLen > 4) {
        temp = 0;
        RtlCopyMemory(&temp, Data + 4, DataLen - 4);
        SpmiWrite32(deviceContext->Chnls, offset + SPMI_REG_WDATA1, temp);
    }

    // Hardware encodes byte count as (DataLen - 1).
    SpmiWrite32(
        deviceContext->Chnls,
        offset + SPMI_REG_CMD0,
        SPMI_FMT_CMD(SPMI_CMD_EXT_REG_WRITE_LONG, Addr, DataLen - 1)
        );

    status = SpmiWaitForStatus(deviceContext->Chnls + offset);

    WdfSpinLockRelease(deviceContext->IoLock);

    if (!NT_SUCCESS(status)) {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "SPMI write failed sid=%u addr=0x%04X %!STATUS!", Sid, Addr, status);
    }

    return status;
}

NTSTATUS
SPMIInterfaceRead(
    _In_ PVOID Context,
    _In_ UINT8 Sid,
    _In_ UINT16 Addr,
    _Out_writes_bytes_(DataLen) UINT8* Data,
    _In_ UINT8 DataLen
    )
{
    PDEVICE_CONTEXT deviceContext = (PDEVICE_CONTEXT)Context;
    NTSTATUS status;
    UINT16 apid;
    ULONG offset;
    ULONG reg;
    UINT8 firstLen;

    if (deviceContext == NULL || Data == NULL || DataLen == 0 || DataLen > SPMI_MAX_TRANS_BYTES) {
        return STATUS_INVALID_PARAMETER;
    }

    status = SpmiResolveApidFromTable(deviceContext->PpidToApid, Sid, Addr, &apid);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    offset = (ULONG)SPMI_EE_APSS * SPMI_CHN_CH_STRIDE + (ULONG)apid * SPMI_OBS_CH_STRIDE;
    if (offset + SPMI_REG_RDATA1 + sizeof(ULONG) > deviceContext->ObsrvrLength) {
        return STATUS_INVALID_PARAMETER;
    }

    WdfSpinLockAcquire(deviceContext->IoLock);

    // Hardware encodes byte count as (DataLen - 1).
    SpmiWrite32(
        deviceContext->Obsrvr,
        offset + SPMI_REG_CMD0,
        SPMI_FMT_CMD(SPMI_CMD_EXT_REG_READ_LONG, Addr, DataLen - 1)
        );

    status = SpmiWaitForStatus(deviceContext->Obsrvr + offset);
    if (NT_SUCCESS(status)) {
        firstLen = DataLen > 4 ? 4 : DataLen;
        reg = SpmiRead32(deviceContext->Obsrvr, offset + SPMI_REG_RDATA0);
        RtlCopyMemory(Data, &reg, firstLen);

        if (DataLen > 4) {
            reg = SpmiRead32(deviceContext->Obsrvr, offset + SPMI_REG_RDATA1);
            RtlCopyMemory(Data + 4, &reg, DataLen - 4);
        }
    }

    WdfSpinLockRelease(deviceContext->IoLock);

    if (!NT_SUCCESS(status)) {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "SPMI read failed sid=%u addr=0x%04X %!STATUS!", Sid, Addr, status);
    }

    return status;
}

NTSTATUS
SPMIInterfaceSetInterruptEnabled(
    _In_ PVOID Context,
    _In_ UINT8 Sid,
    _In_ UINT16 Addr,
    _In_ BOOLEAN Enabled
    )
{
    PDEVICE_CONTEXT deviceContext = (PDEVICE_CONTEXT)Context;
    NTSTATUS status;
    UINT16 apid;
    ULONG offset;

    if (deviceContext == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    status = SpmiResolveApidFromTable(deviceContext->PpidToIrqApid, Sid, Addr, &apid);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    if (deviceContext->ApidData[apid].IrqEe != SPMI_EE_APSS) {
        return STATUS_ACCESS_DENIED;
    }

    offset = (ULONG)apid * SPMI_CHN_CH_STRIDE;
    if (offset + SPMI_PIC_ACC_ENABLE_OFFSET + sizeof(ULONG) > deviceContext->ChnlsLength) {
        return STATUS_INVALID_PARAMETER;
    }

    WdfSpinLockAcquire(deviceContext->IoLock);
    SpmiWrite32(
        deviceContext->Chnls,
        offset + SPMI_PIC_ACC_ENABLE_OFFSET,
        Enabled ? SPMI_PIC_ACC_ENABLE_BIT : 0
        );
    WdfSpinLockRelease(deviceContext->IoLock);

    return STATUS_SUCCESS;
}

NTSTATUS
SPMIInterfaceQueryInterruptStatus(
    _In_ PVOID Context,
    _In_ UINT8 Sid,
    _In_ UINT16 Addr,
    _Out_ PUINT8 StatusMask
    )
{
    PDEVICE_CONTEXT deviceContext = (PDEVICE_CONTEXT)Context;
    NTSTATUS status;
    UINT16 apid;
    ULONG offset;
    ULONG reg;

    if (deviceContext == NULL || StatusMask == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    *StatusMask = 0;

    status = SpmiResolveApidFromTable(deviceContext->PpidToIrqApid, Sid, Addr, &apid);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    if (deviceContext->ApidData[apid].IrqEe != SPMI_EE_APSS) {
        return STATUS_ACCESS_DENIED;
    }

    offset = (ULONG)apid * SPMI_CHN_CH_STRIDE;
    if (offset + SPMI_PIC_IRQ_STATUS_OFFSET + sizeof(ULONG) > deviceContext->ChnlsLength) {
        return STATUS_INVALID_PARAMETER;
    }

    WdfSpinLockAcquire(deviceContext->IoLock);
    reg = SpmiRead32(deviceContext->Chnls, offset + SPMI_PIC_IRQ_STATUS_OFFSET);
    WdfSpinLockRelease(deviceContext->IoLock);

    *StatusMask = (UINT8)(reg & 0xFF);
    return STATUS_SUCCESS;
}

NTSTATUS
SPMIInterfaceClearInterrupt(
    _In_ PVOID Context,
    _In_ UINT8 Sid,
    _In_ UINT16 Addr,
    _In_ UINT8 Mask
    )
{
    PDEVICE_CONTEXT deviceContext = (PDEVICE_CONTEXT)Context;
    NTSTATUS status;
    UINT16 apid;
    ULONG offset;

    if (deviceContext == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    status = SpmiResolveApidFromTable(deviceContext->PpidToIrqApid, Sid, Addr, &apid);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    if (deviceContext->ApidData[apid].IrqEe != SPMI_EE_APSS) {
        return STATUS_ACCESS_DENIED;
    }

    offset = (ULONG)apid * SPMI_CHN_CH_STRIDE;
    if (offset + SPMI_PIC_IRQ_CLEAR_OFFSET + sizeof(ULONG) > deviceContext->ChnlsLength) {
        return STATUS_INVALID_PARAMETER;
    }

    WdfSpinLockAcquire(deviceContext->IoLock);
    SpmiWrite32(deviceContext->Chnls, offset + SPMI_PIC_IRQ_CLEAR_OFFSET, Mask);
    WdfSpinLockRelease(deviceContext->IoLock);

    return STATUS_SUCCESS;
}

static VOID
SpmiReadApidMap(
    _Inout_ PDEVICE_CONTEXT Context
    )
{
    RtlZeroMemory(Context->PpidToApid, sizeof(Context->PpidToApid));
    RtlZeroMemory(Context->PpidToIrqApid, sizeof(Context->PpidToIrqApid));
    RtlZeroMemory(Context->ApidData, sizeof(Context->ApidData));

    for (UINT16 i = 0; i < SPMI_MAX_PERIPH; i++) {
        ULONG mapOffset = SPMI_APID_MAP_OFFSET + (ULONG)i * SPMI_CH_STRIDE;
        ULONG ownOffset = SPMI_OWNERSHIP_OFFSET + (ULONG)i * SPMI_CH_STRIDE;
        ULONG regVal;
        UINT16 ppid;
        BOOLEAN isIrqEe;
        BOOLEAN valid;

        if (mapOffset + sizeof(ULONG) > Context->CoreLength ||
            ownOffset + sizeof(ULONG) > Context->CnfgLength) {
            break;
        }

        regVal = SpmiRead32(Context->Core, mapOffset);
        if (regVal == 0) {
            continue;
        }

        ppid = (UINT16)((regVal >> 8) & 0xFFF);
        isIrqEe = (regVal & (1U << 24)) != 0;

        regVal = SpmiRead32(Context->Cnfg, ownOffset);
        Context->ApidData[i].WriteEe = (UINT8)(regVal & 0x7);
        Context->ApidData[i].IrqEe = isIrqEe ? Context->ApidData[i].WriteEe : 0xFF;
        Context->ApidData[i].Ppid = ppid;

        valid = (Context->PpidToApid[ppid] & SPMI_APID_VALID) != 0;
        if (!valid || Context->ApidData[i].WriteEe == SPMI_EE_APSS) {
            Context->PpidToApid[ppid] = (UINT16)(i | SPMI_APID_VALID);
        }

        if (isIrqEe && Context->ApidData[i].IrqEe == SPMI_EE_APSS) {
            Context->PpidToIrqApid[ppid] = (UINT16)(i | SPMI_APID_VALID);
        } else if ((Context->PpidToIrqApid[ppid] & SPMI_APID_VALID) == 0 && isIrqEe) {
            Context->PpidToIrqApid[ppid] = (UINT16)(i | SPMI_APID_VALID);
        }
    }
}

static VOID
SpmiMaskAllApssInterrupts(
    _In_ PDEVICE_CONTEXT Context
    )
{
    for (UINT16 apid = 0; apid < SPMI_MAX_PERIPH; apid++) {
        ULONG offset;

        if (Context->ApidData[apid].Ppid == 0 ||
            Context->ApidData[apid].IrqEe != SPMI_EE_APSS) {
            continue;
        }

        offset = (ULONG)apid * SPMI_CHN_CH_STRIDE;
        if (offset + SPMI_PIC_IRQ_CLEAR_OFFSET + sizeof(ULONG) > Context->ChnlsLength) {
            break;
        }

        SpmiWrite32(Context->Chnls, offset + SPMI_PIC_ACC_ENABLE_OFFSET, 0);
        SpmiWrite32(Context->Chnls, offset + SPMI_PIC_IRQ_CLEAR_OFFSET, 0xFF);
    }
}

static NTSTATUS
SpmiMapSingleWindow(
    _In_ PHYSICAL_ADDRESS PhysicalAddress,
    _In_ ULONG Length,
    _Out_ PUCHAR* MappedBase,
    _Out_ PULONG MappedLength
    )
{
    PVOID mapped = MmMapIoSpaceEx(PhysicalAddress, Length, PAGE_NOCACHE | PAGE_READWRITE);
    if (mapped == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    *MappedBase = (PUCHAR)mapped;
    *MappedLength = Length;
    return STATUS_SUCCESS;
}

static NTSTATUS
SpmiMapResources(
    _Inout_ PDEVICE_CONTEXT Context,
    _In_ WDFCMRESLIST ResourcesTranslated
    )
{
    PCM_PARTIAL_RESOURCE_DESCRIPTOR memDescs[5] = { 0 };
    ULONG memCount = 0;
    ULONG total = WdfCmResourceListGetCount(ResourcesTranslated);
    NTSTATUS status;

    for (ULONG i = 0; i < total; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR desc = WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
        if (desc->Type == CmResourceTypeMemory) {
            if (memCount < ARRAYSIZE(memDescs)) {
                memDescs[memCount] = desc;
            }
            memCount++;
        }
    }

    if (memCount == 1) {
        PHYSICAL_ADDRESS base = memDescs[0]->u.Memory.Start;
        PHYSICAL_ADDRESS addr;

        if (memDescs[0]->u.Memory.Length < SPMI_COMBINED_MIN_LENGTH) {
            return STATUS_INSUFFICIENT_RESOURCES;
        }

        addr.QuadPart = base.QuadPart + SPMI_CORE_OFFSET;
        status = SpmiMapSingleWindow(addr, SPMI_CORE_LENGTH, &Context->Core, &Context->CoreLength);
        if (!NT_SUCCESS(status)) {
            return status;
        }

        addr.QuadPart = base.QuadPart + SPMI_CHNLS_OFFSET;
        status = SpmiMapSingleWindow(addr, SPMI_CHNLS_LENGTH, &Context->Chnls, &Context->ChnlsLength);
        if (!NT_SUCCESS(status)) {
            return status;
        }

        addr.QuadPart = base.QuadPart + SPMI_OBSRVR_OFFSET;
        status = SpmiMapSingleWindow(addr, SPMI_OBSRVR_LENGTH, &Context->Obsrvr, &Context->ObsrvrLength);
        if (!NT_SUCCESS(status)) {
            return status;
        }

        addr.QuadPart = base.QuadPart + SPMI_INTR_OFFSET;
        status = SpmiMapSingleWindow(addr, SPMI_INTR_LENGTH, &Context->Intr, &Context->IntrLength);
        if (!NT_SUCCESS(status)) {
            return status;
        }

        addr.QuadPart = base.QuadPart + SPMI_CNFG_OFFSET;
        status = SpmiMapSingleWindow(addr, SPMI_CNFG_LENGTH, &Context->Cnfg, &Context->CnfgLength);
        return status;
    }

    if (memCount == 5) {
        status = SpmiMapSingleWindow(memDescs[0]->u.Memory.Start, memDescs[0]->u.Memory.Length, &Context->Core, &Context->CoreLength);
        if (!NT_SUCCESS(status)) {
            return status;
        }

        status = SpmiMapSingleWindow(memDescs[1]->u.Memory.Start, memDescs[1]->u.Memory.Length, &Context->Chnls, &Context->ChnlsLength);
        if (!NT_SUCCESS(status)) {
            return status;
        }

        status = SpmiMapSingleWindow(memDescs[2]->u.Memory.Start, memDescs[2]->u.Memory.Length, &Context->Obsrvr, &Context->ObsrvrLength);
        if (!NT_SUCCESS(status)) {
            return status;
        }

        status = SpmiMapSingleWindow(memDescs[3]->u.Memory.Start, memDescs[3]->u.Memory.Length, &Context->Intr, &Context->IntrLength);
        if (!NT_SUCCESS(status)) {
            return status;
        }

        status = SpmiMapSingleWindow(memDescs[4]->u.Memory.Start, memDescs[4]->u.Memory.Length, &Context->Cnfg, &Context->CnfgLength);
        return status;
    }

    return STATUS_INSUFFICIENT_RESOURCES;
}

NTSTATUS
SPMIPrepareHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesRaw,
    _In_ WDFCMRESLIST ResourcesTranslated
    )
{
    PDEVICE_CONTEXT deviceContext;
    SPMI_INTERFACE spmiInterface;
    WDF_QUERY_INTERFACE_CONFIG queryConfig;
    NTSTATUS status;
    ULONG version;

    UNREFERENCED_PARAMETER(ResourcesRaw);

    deviceContext = DeviceGetContext(Device);

    status = SpmiMapResources(deviceContext, ResourcesTranslated);
    if (!NT_SUCCESS(status)) {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "SpmiMapResources failed %!STATUS!", status);
        return status;
    }

    version = SpmiRead32(deviceContext->Core, SPMI_REG_VERSION);
    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "SPMI Arbiter version 0x%08X", version);

    if (version < SPMI_VERSION_V5 || version >= SPMI_VERSION_V7) {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "Unsupported SPMI Arbiter version 0x%08X", version);
        return STATUS_NOT_SUPPORTED;
    }

    SpmiReadApidMap(deviceContext);
    SpmiMaskAllApssInterrupts(deviceContext);

    RtlZeroMemory(&spmiInterface, sizeof(spmiInterface));
    spmiInterface.Interface.Size = sizeof(spmiInterface);
    spmiInterface.Interface.Version = 1;
    spmiInterface.Interface.Context = deviceContext;
    spmiInterface.Interface.InterfaceReference = WdfDeviceInterfaceReferenceNoOp;
    spmiInterface.Interface.InterfaceDereference = WdfDeviceInterfaceDereferenceNoOp;
    spmiInterface.Read = SPMIInterfaceRead;
    spmiInterface.Write = SPMIInterfaceWrite;
    spmiInterface.SetInterruptEnabled = SPMIInterfaceSetInterruptEnabled;
    spmiInterface.QueryInterruptStatus = SPMIInterfaceQueryInterruptStatus;
    spmiInterface.ClearInterrupt = SPMIInterfaceClearInterrupt;

    WDF_QUERY_INTERFACE_CONFIG_INIT(
        &queryConfig,
        (PINTERFACE)&spmiInterface,
        &GUID_SPMI_INTERFACE,
        NULL
        );

    status = WdfDeviceAddQueryInterface(Device, &queryConfig);
    if (!NT_SUCCESS(status)) {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "WdfDeviceAddQueryInterface failed %!STATUS!", status);
        return status;
    }

    return STATUS_SUCCESS;
}

NTSTATUS
SPMIReleaseHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesTranslated
    )
{
    PDEVICE_CONTEXT deviceContext = DeviceGetContext(Device);

    UNREFERENCED_PARAMETER(ResourcesTranslated);

    if (deviceContext->Core != NULL) {
        MmUnmapIoSpace(deviceContext->Core, deviceContext->CoreLength);
        deviceContext->Core = NULL;
        deviceContext->CoreLength = 0;
    }

    if (deviceContext->Chnls != NULL) {
        MmUnmapIoSpace(deviceContext->Chnls, deviceContext->ChnlsLength);
        deviceContext->Chnls = NULL;
        deviceContext->ChnlsLength = 0;
    }

    if (deviceContext->Obsrvr != NULL) {
        MmUnmapIoSpace(deviceContext->Obsrvr, deviceContext->ObsrvrLength);
        deviceContext->Obsrvr = NULL;
        deviceContext->ObsrvrLength = 0;
    }

    if (deviceContext->Intr != NULL) {
        MmUnmapIoSpace(deviceContext->Intr, deviceContext->IntrLength);
        deviceContext->Intr = NULL;
        deviceContext->IntrLength = 0;
    }

    if (deviceContext->Cnfg != NULL) {
        MmUnmapIoSpace(deviceContext->Cnfg, deviceContext->CnfgLength);
        deviceContext->Cnfg = NULL;
        deviceContext->CnfgLength = 0;
    }

    return STATUS_SUCCESS;
}

NTSTATUS
SPMICreateDevice(
    _Inout_ PWDFDEVICE_INIT DeviceInit
    )
{
    WDF_OBJECT_ATTRIBUTES deviceAttributes;
    WDF_OBJECT_ATTRIBUTES lockAttributes;
    WDF_PNPPOWER_EVENT_CALLBACKS pnpCallbacks;
    PDEVICE_CONTEXT deviceContext;
    WDFDEVICE device;
    NTSTATUS status;
    DECLARE_CONST_UNICODE_STRING(dosDeviceName, SPMI_SYMBOLIC_NAME_STRING);

    PAGED_CODE();

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnpCallbacks);
    pnpCallbacks.EvtDevicePrepareHardware = SPMIPrepareHardware;
    pnpCallbacks.EvtDeviceReleaseHardware = SPMIReleaseHardware;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnpCallbacks);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&deviceAttributes, DEVICE_CONTEXT);

    status = WdfDeviceCreate(&DeviceInit, &deviceAttributes, &device);
    if (!NT_SUCCESS(status)) {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "WdfDeviceCreate failed %!STATUS!", status);
        return status;
    }

    deviceContext = DeviceGetContext(device);
    deviceContext->Device = device;

    WDF_OBJECT_ATTRIBUTES_INIT(&lockAttributes);
    lockAttributes.ParentObject = device;

    status = WdfSpinLockCreate(&lockAttributes, &deviceContext->IoLock);
    if (!NT_SUCCESS(status)) {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "WdfSpinLockCreate failed %!STATUS!", status);
        return status;
    }

    status = WdfDeviceCreateSymbolicLink(device, &dosDeviceName);
    if (!NT_SUCCESS(status)) {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "WdfDeviceCreateSymbolicLink failed %!STATUS!", status);
        return status;
    }

    return STATUS_SUCCESS;
}
