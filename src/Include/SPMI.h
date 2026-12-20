// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2012-2015, 2016-2021, The Linux Foundation. All rights reserved.
 * Copyright (c) 2021-2022 Qualcomm Innovation Center, Inc. All rights reserved.
 * Copyright (c) 2026 NORTCHOT
 */
#pragma once

typedef
NTSTATUS
(*PSPMI_READ)(
    _In_ PVOID Context,
    _In_ UINT8 Sid,
    _In_ UINT16 Addr,
    _Out_writes_bytes_(DataLen) UINT8* Data,
    _In_ UINT8 DataLen
    );

typedef
NTSTATUS
(*PSPMI_WRITE)(
    _In_ PVOID Context,
    _In_ UINT8 Sid,
    _In_ UINT16 Addr,
    _In_reads_bytes_(DataLen) UINT8* Data,
    _In_ UINT8 DataLen
    );

typedef
NTSTATUS
(*PSPMI_SET_INT_ENABLED)(
    _In_ PVOID Context,
    _In_ UINT8 Sid,
    _In_ UINT16 Addr,
    _In_ BOOLEAN Enabled
    );

typedef
NTSTATUS
(*PSPMI_CLEAR_INT)(
    _In_ PVOID Context,
    _In_ UINT8 Sid,
    _In_ UINT16 Addr,
    _In_ UINT8 Mask
    );

#define SPMI_SYMBOLIC_NAME_STRING L"\\DosDevices\\SPMI"

// {5BD94292-BA06-4AA0-96DA-80148B254A4E}
DEFINE_GUID(GUID_SPMI_INTERFACE,
    0x5bd94292, 0xba06, 0x4aa0, 0x96, 0xda, 0x80, 0x14, 0x8b, 0x25, 0x4a, 0x4e);

typedef struct _SPMI_INTERFACE
{
    INTERFACE Interface;
    PSPMI_READ Read;
    PSPMI_WRITE Write;
    PSPMI_SET_INT_ENABLED SetInterruptEnabled;
    PSPMI_CLEAR_INT ClearInterrupt;
} SPMI_INTERFACE, *PSPMI_INTERFACE;
