/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/* Error codes: mapping to io_Error, HCI status mapping, names. */

#include "bluetooth.h"
#include "errors.h"

static BYTE hci_to_ioerr(UBYTE s)
{
    switch (s) {
    case ERROR_CODE_PAGE_TIMEOUT:
    case ERROR_CODE_CONNECTION_TIMEOUT:
    case ERROR_CODE_LMP_RESPONSE_TIMEOUT_LL_RESPONSE_TIMEOUT:
    case ERROR_CODE_CONNECTION_ACCEPT_TIMEOUT_EXCEEDED:
        return BTIOERR_TIMEOUT;
    case ERROR_CODE_AUTHENTICATION_FAILURE:
    case ERROR_CODE_PAIRING_NOT_ALLOWED:
    case ERROR_CODE_INSUFFICIENT_SECURITY:
        return BTIOERR_AUTHFAIL;
    case ERROR_CODE_PIN_OR_KEY_MISSING:
        return BTIOERR_NOTPAIRED;
    case ERROR_CODE_CONNECTION_REJECTED_DUE_TO_LIMITED_RESOURCES:
    case ERROR_CODE_CONNECTION_REJECTED_DUE_TO_SECURITY_REASONS:
    case ERROR_CODE_CONNECTION_REJECTED_DUE_TO_UNACCEPTABLE_BD_ADDR:
    case ERROR_CODE_CONNECTION_REJECTED_DUE_TO_NO_SUITABLE_CHANNEL_FOUND:
    case ERROR_CODE_REMOTE_USER_TERMINATED_CONNECTION:
    case ERROR_CODE_UNSUPPORTED_REMOTE_FEATURE_UNSUPPORTED_LMP_FEATURE:
        return BTIOERR_REJECTED;
    case ERROR_CODE_MEMORY_CAPACITY_EXCEEDED:
    case BTSTACK_MEMORY_ALLOC_FAILED:
        return BTIOERR_NOMEM;
    case ERROR_CODE_CONNECTION_LIMIT_EXCEEDED:
    case ERROR_CODE_ACL_CONNECTION_ALREADY_EXISTS:
        return BTIOERR_LIMIT;
    case ERROR_CODE_UNKNOWN_CONNECTION_IDENTIFIER:
        return BTIOERR_NOTCONNECTED;
    case ERROR_CODE_COMMAND_DISALLOWED:
    case BTSTACK_BUSY:
    case BTSTACK_ACL_BUFFERS_FULL:
        return BTIOERR_BUSY;
    case ERROR_CODE_HARDWARE_FAILURE:
        return BTIOERR_HWFAIL;
    case ERROR_CODE_CONNECTION_FAILED_TO_BE_ESTABLISHED:
    case ERROR_CODE_REMOTE_DEVICE_TERMINATED_CONNECTION_DUE_TO_LOW_RESOURCES:
    case ERROR_CODE_REMOTE_DEVICE_TERMINATED_CONNECTION_DUE_TO_POWER_OFF:
        return BTIOERR_CONNFAIL;
    case ERROR_CODE_CONNECTION_TERMINATED_BY_LOCAL_HOST:
        return BTIOERR_CANCELLED;
    default:
        return BTIOERR_PROTOCOL;
    }
}

BYTE err_to_ioerr(BTErr e)
{
    if (e == BT_OK)
        return 0;
    if (e < 0 && e >= -BTIOERR_FILE)
        return (BYTE)-e;
    if (BTERR_IS_EXEC(e))
        return (BYTE)(e - BTERR_EXEC_BASE);
    if (BTERR_IS_HCI(e))
        return hci_to_ioerr((UBYTE)(BTERR_HCI_BASE - e));
    return BTIOERR_INTERNAL;
}

BTErr err_from_status(UBYTE status)
{
    return status ? BTERR_HCI(status) : BT_OK;
}

const char *err_name(BTErr e)
{
    static const char *const names[BTIOERR_FILE + 1] = {
        "OK", "NOTREADY", "NOMEM", "BADHANDLE", "NOTFOUND", "BUSY", "TIMEOUT",
        "REJECTED", "AUTHFAIL", "NOTCONNECTED", "CONNFAIL", "UNSUPPORTED",
        "LIMIT", "HWFAIL", "FIRMWARE", "INUSE", "BADPARAM", "OVERFLOW",
        "CANCELLED", "NOTPAIRED", "PROTOCOL", "STOPPED", "INTERNAL", "FILE"
    };

    if (e == BT_OK)
        return names[0];
    if (e < 0 && e >= -BTIOERR_FILE)
        return names[-e];
    if (BTERR_IS_HCI(e))
        return "HCI";
    switch (e) {
    case BTERR_OPENFAIL:   return "OPENFAIL";
    case BTERR_ABORTED:    return "ABORTED";
    case BTERR_NOCMD:      return "NOCMD";
    case BTERR_BADLENGTH:  return "BADLENGTH";
    case BTERR_BADADDRESS: return "BADADDRESS";
    default:               return "UNKNOWN";
    }
}
