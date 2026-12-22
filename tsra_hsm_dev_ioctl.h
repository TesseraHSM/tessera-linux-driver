/* SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef _LINUX_TSRA_HSM_DEV_IOCTL_H
#define _LINUX_TSRA_HSM_DEV_IOCTL_H

#include <linux/types.h>
#include <linux/ioctl.h>
#ifdef __KERNEL__
#include <linux/build_bug.h>
#else
#include <assert.h>
#endif
#include "tsra_ctrl_dev_ioctl.h"

enum CP_CMD_SET {
		CP_CMD_SESSION_GENERIC = 0x0,
		CP_CMD_SET_DATA_XFER = 0x1
	 };


#define TSRA_OPCODE_FLOW_NO_SESSION 0
#define TSRA_OPCODE_FLOW_OPEN_SESSION 1
#define TSRA_OPCODE_FLOW_CLOSE_SESSION 2
#define TSRA_OPCODE_FLOW_IN_SESSION 3


#define TSRA_IOCTL_OPCODE_SESSION_VALID(_op_code)        \
	((_op_code == TSRA_OPCODE_FLOW_NO_SESSION) ||    \
	 (_op_code == TSRA_OPCODE_FLOW_OPEN_SESSION) ||  \
	 (_op_code == TSRA_OPCODE_FLOW_CLOSE_SESSION) || \
	 (_op_code == TSRA_OPCODE_FLOW_IN_SESSION))

/*
 * struct tsra_ioctl_header
 * All ioctls must have the following header at offset 0
 * szioctldata -> Has the length of the full ioctl
 * appcmdid --> User specific context that is echoed back in the output buffer
 * timeout ---> timeout specified (Usage depends on ioctl)
 * flags ---> Undefined at this time (always 0)
 */

struct tsra_ioctl_header {
	__u32 szioctldata; //Total Size of the input and output data
	__u32 appcmdid;
	__u32 timeout;
	__u32 flags;
};

union SessionControlFlags {
	struct _flags {
		/// opcode carried in the sqe
		/// specifies whether the opcode
		/// is of type open, close, in or
		/// none
		__u8 opcode : 2;

		/// valid_session_id
		/// When set to true, this indicates
		/// that the session id in the SQE is
		/// defined.
		__u8 session_id_is_valid : 1;
		__u8 rsvd : 5;
	} u;

	__u8 val;
};

/*
 * definitions for the new ioctl buffer
 * Encompass the functionality in the new
 * SQE and CQE formats.
 * Ioctl buffer with 2 8K buffers cannot be
 * allocated on the stack
 *  So pass pointers to source and destination
 *  buffers
 *
 *  tsra_cp_generic_ioctl_indata and
 *  tsra_cp_generic_ioctl_indata are input and output
 *  buffers for the ioctl for sending commands to the device
 *  without session validation support.
 *  Same input and output structures are used for both legacy
 *  and session ioctls.
 */

struct tsra_cp_generic_ioctl_indata {
	__u64 ctxt;
	__u16 opc;
	__u16 cmdset;
	__u8 psdt;

	__u32 src_length;
	__u8 *src_buf;
	__u32 dst_length;
	__u8 *dst_buf;
	union {
		__u8 val[20];
		struct {
			__u16 key_id;
			__u8 rsvd[18];
		} key;

		struct {
			union SessionControlFlags session_control_flags;
			__u8 rsvd1;
			__u16 session_id;
			__u8 rsvd2[16];
		} session_data;
	} u;
};

/*
 * tsra_cp_generic_ioctl_outdata
 * Contains output data returned by the driver upon
 * completion of a ioctl.
 *
 * ctxt: Application defined context that is provided
 *  in the input buffer that is echoed by the driver back
 *  in the output buffer. THis allows the application to
 *  associate a request with its completion
 *
 *  status: This contains status for the execution of the
 *     command on the device. This is Gen 1 device specific.
 *     A value of zero implies success. All other values indicate
 *     failure.
 *
 *  byte_count. Indicates the number of bytes returned by the device
 *    in the user buffers (provided in the input buffer).
 *    The meaning of this field is defined by the application.
 *
 *  ioctl_extended_status.
 *    Used to return specific error values by the driver in case
 *    a ioctl fails. This field is defined only if the ioctl has failed.
 *    For example driver is not able to allocate memory or driver has
 *    triggered session specific failures. Please refer to
 *    TSRA_CP_GENERIC_IOCTL_ERROR_STATUS codes for all possible values.
 *    A value of 0 means success
 */

struct tsra_cp_generic_ioctl_outdata {
	__u64 ctxt;
	__u32 status;
	union {
		__u8 val[8];
		struct {
			__u16 key_id;
			__u16 rsvd_1;
			__u32 rsvd_2;
		} key;

		struct {
			__u32 byte_count;
			__u32 ioctl_extended_status;
		} generic;
	} u;
};

struct tsra_cp_generic_cmd {
	struct tsra_ioctl_header hdr;
	struct tsra_cp_generic_ioctl_indata in;
	struct tsra_cp_generic_ioctl_outdata out;
};

/*TSRA_CTRL_PATH_GENERIC_IOCTL
 * Legacy ioctl for HSM commands over the HSM channel
 * This ioctl can be used when session data is not sent over the
 * channel.
 * This ioctl uses the tsra_cp_generic_cmd for the ioctl buffer
 */
#define TSRA_CTRL_PATH_GENERIC_IOCTL \
	_IOWR('B', 0x2, struct tsra_cp_generic_cmd)

/* TSRA_CTRL_PATH_GENERIC_IOCTL_SESSION
 * This ioctl also uses the tsra_cp_generic_cmd for the ioctl buffer
 * Session aware ioctl that allows caller to pass session opcode
 * and session id as part of the command to the device
 * Please refer to the design document for session handling
 */
#define TSRA_CTRL_PATH_GENERIC_IOCTL_SESSION \
	_IOWR('B', 0x3, struct tsra_cp_generic_cmd)

/*
 * ioctl :- TSRA_GET_DEV_INFO_IOCTL
 * This ioctl is used to query device information.
 * This is available on the hsm interface
 */
#define TSRA_GET_DEV_INFO_IOCTL _IOWR('B', 0x4, struct tsra_ctrl_dev_info)



typedef enum {
	ABORT_TYPE_RESERVED = 0, // RESERVED For Driver Use
	ABORT_TYPE_APP_L2_CTRL_NSSR =
		1, // Application Initiated L2 Abort With NSSR
	ABORT_TYPE_APP_L2_CTRL_RESET =
		2, // Application Initiated L2 Abort With CTRL Disable and enable
	ABORT_TYPE_MAX = ABORT_TYPE_APP_L2_CTRL_RESET + 1,
} abort_type;

typedef enum {
	ABORT_STATUS_SUCCESS = 0, // Abort Successful
	ABORT_STATUS_ALREADY_IN_PROGRESS = 1, // Abort Already Done
	ABORT_STATUS_INVALID_DEVICE_STATE =
		2, // Device is not in the state to perform abort
	ABORT_STATUS_FAILED = 3, // Abort Failed
	ABORT_STATUS_INVALID_TYPE = 4, // Invalid Abort Type
	ABORT_STATUS_TIMED_OUT =
		5, // Driver could not complete the abort in time
	ABORT_STATUS_NOT_SUPPORTED = 6, // Abort Not Supported
} abort_status;

struct reset_device_ioctl_indata {
	u32 abort_type;
	u32 rsvd[20];
};

struct reset_device_ioctl_outdata {
	u32 abort_sts;
	u32 rsvd[20];
};

struct reset_device_data {
	struct tsra_ioctl_header hdr;
	u64 ctxt;
	struct reset_device_ioctl_indata rst_in_data;
	struct reset_device_ioctl_outdata rst_out_data;
	u32 rsvd[20];
};

#define TSRA_IOCTL_RESET_DEVICE _IOWR('B', 0x6, struct reset_device_data)


/*
 * struct tsra_ctrl_data_xfer_cmd
 * This structure is used for the data transfer ioctl.
 * It contains the generic command structure and the data transfer buffers
 * The data transfer buffers are defined in the tsra_hsm_dataxfer_buffers structure
 * The data transfer buffers can be used to transfer data to the device
 * The maximum number of buffers is defined by TSRA_MAX_DATA_XFER_BUFFERS
 * The maximum size of each buffer is defined by TSRA_MAX_DATA_XFER_PER_BUFFER
 *
 * Please note that this structure is defined this way for use to reuse the common IOCTL
 * functionality which is already there tsra_cp_generic_cmd. All the functions which takes
 * tsra_cp_generic_cmd as input will work with this structure as well.
 *
 * The only difference between this structure and tsra_cp_generic_cmd is that this structure
 * has data transfer buffers which are used to transfer data to the device. The data
 * transfer buffers are defined in the tsra_hsm_dataxfer_buffers structure.
 *
*/
#define TSRA_MAX_DATA_XFER_BUFFERS 64
#define TSRA_MAX_DATA_XFER_PER_BUFFER (64 * 1024)

/*
 * Per-buffer flags. By default a data transfer buffer is read by the device
 * (DMA_TO_DEVICE). TSRA_DATA_XFER_BUF_DEV_WRITE marks a buffer the device
 * writes (DMA_FROM_DEVICE), e.g. the output of an out-of-band crypto op.
 * The flags word occupies what was previously implicit padding, so the
 * structure layout is unchanged. Unknown bits are rejected.
 */
#define TSRA_DATA_XFER_BUF_DEV_WRITE 0x1u
#define TSRA_DATA_XFER_BUF_FLAGS_MASK (TSRA_DATA_XFER_BUF_DEV_WRITE)

struct tsra_hsm_dataxfer_buffers {
	__u32 buffer_cnt;
	__u32 rsvd0;

	struct {
		__u32 xfer_length;
		__u32 flags;
		__u8 *buf_addr;
	} buffers[TSRA_MAX_DATA_XFER_BUFFERS];

	__u32 rsvd[128];
};

static_assert(sizeof(struct tsra_hsm_dataxfer_buffers) == 1544,
	      "Data transfer buffer layout must retain its 64-bit ioctl ABI size");

struct tsra_ctrl_data_xfer_cmd {
	struct tsra_cp_generic_cmd generic_cmd;
	struct tsra_hsm_dataxfer_buffers dataxfer_buffers;
};

#define TSRA_CTRL_PATH_DATA_XFER \
	_IOWR('B', 0x7, struct tsra_ctrl_data_xfer_cmd)

/*
 * Gen2-only transport. The generic prefix retains all buffer validation and
 * process-ownership checks. op is 0 (capability probe, no device command),
 * 1 (sealed TBOR) or 2 (session flush).
 * tag/iv are input request and output response seals, never payload bytes.
 * The legacy generic and DATA_XFER ABIs are unchanged.
 */
struct tsra_tbor_transport {
	__u32 op;
	__u32 frame_id;
	__u32 key_index;
	__u32 aad_length;
	__u8 tag[16];
	__u8 iv[12];
	__u16 error;
	__u16 reserved;
};

struct tsra_tbor_secure_cmd {
	struct tsra_ctrl_data_xfer_cmd data_xfer_cmd;
	struct tsra_tbor_transport transport;
};

static_assert(sizeof(struct tsra_tbor_transport) == 48);
static_assert(sizeof(struct tsra_ctrl_data_xfer_cmd) == 1656);
static_assert(sizeof(struct tsra_tbor_secure_cmd) == 1704);
static_assert(__builtin_offsetof(struct tsra_tbor_secure_cmd,
				transport) == 1656);

/*
 * One Gen2 secure entry point: count 0 uses generic CP (cmdset 0),
 * count 1..64 uses directional OOB (cmdset 1). Probe and flush require
 * count 0 and no CP buffers. This replaces both earlier secure ABIs;
 * userspace and driver must be upgraded together.
 */
#define TSRA_CTRL_PATH_ENCRYPT_DECRYPT \
	_IOWR('B', 0x8, struct tsra_tbor_secure_cmd)

#endif //_LINUX_TSRA_HSM_DEV_IOCTL_H
