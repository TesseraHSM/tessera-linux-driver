/* SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef _LINUX_TSRA_HSM_GEN2_H
#define _LINUX_TSRA_HSM_GEN2_H

#include <linux/types.h>
#include <linux/build_bug.h>
#include <linux/string.h>
#include "tsra_hsm_dev_ioctl.h"

/*
 * Gen 2 HSM (control path) queue entries.
 *
 * The HSM command code builds the legacy 64 byte submission entry and parses
 * the legacy 16 byte completion entry (tsra_hsm_cmd.h). Devices whose
 * tsra_hw_layout sets hsm_gen2 use the entries below on the wire; the HSM
 * queue operations (tsra_hsm.c) convert between the two layouts.
 */

#define TSRA_HSM_GEN2_SQE_SZ 128
#define TSRA_HSM_GEN2_CQE_SZ 64

/*
 * Gen2 DW0 opcode (`op`). This occupies the entire first byte of the SQE/CQE
 * (no sub-fields) and must match the Duo wire protocol's DuoOp enum
 * bit-for-bit (tsra_fw_hsm_io::duo::DuoOp / DuoCmdDword.op): the Gen2 HSM
 * only speaks TBOR, so there is no MBOR opcode. PSDT is implicitly PRP-only
 * and session flow is implied by which opcode is selected, so neither has a
 * dedicated bit here.
 */
#define TSRA_HSM_GEN2_OP_TBOR 0
#define TSRA_HSM_GEN2_OP_TBOR_SECURE 1
#define TSRA_HSM_GEN2_OP_FLUSH_SESSION 2

static inline int tsra_hsm_gen2_validate_secure_cmd(
	const struct tsra_tbor_secure_cmd *secure)
{
	const struct tsra_cp_generic_cmd *generic = &secure->data_xfer_cmd.generic_cmd;
	const struct tsra_tbor_transport *transport = &secure->transport;
	u32 count = secure->data_xfer_cmd.dataxfer_buffers.buffer_cnt;

	if (generic->hdr.szioctldata != sizeof(*secure) ||
	    count > TSRA_MAX_DATA_XFER_BUFFERS ||
	    generic->in.cmdset != (count ? CP_CMD_SET_DATA_XFER : CP_CMD_SESSION_GENERIC) ||
	    generic->in.opc != 2 ||
	    generic->in.u.session_data.session_control_flags.val !=
		(TSRA_OPCODE_FLOW_IN_SESSION | 4) ||
	    transport->reserved || transport->frame_id > 255 ||
	    transport->aad_length || transport->key_index)
		return -1;

	switch (transport->op) {
	case 0: /* Capability probe: no device submission or OOB pinning. */
	case TSRA_HSM_GEN2_OP_FLUSH_SESSION:
		return count || generic->in.src_length || generic->in.dst_length ? -1 : 0;
	case TSRA_HSM_GEN2_OP_TBOR_SECURE:
		return !generic->in.src_length || !generic->in.dst_length ? -1 : 0;
	default:
		return -1;
	}
}

struct __packed tsra_hsm_gen2_sqe_buf {
	u32 len;
	u64 prp1;
	u64 prp2;
};

struct __packed tsra_hsm_gen2_secure {
	u32 frame_id;
	u32 key_index;
	u32 reserved;
	u8 tag[16];
	u8 iv[12];
	u32 aad_length;
	u32 reserved_tail[5];
};

static_assert(sizeof(struct tsra_hsm_gen2_secure) == 64);

struct __packed tsra_hsm_gen2_sqe {
	u8 op; /* TSRA_HSM_GEN2_OP_* */
	u8 hint;
	u16 cmd_id;
	u16 session_id;
	u8 qtm_category_hint;
	u8 rsvd1;
	u64 oob_prp;
	u32 oob_len;
	u32 rsvd2;
	struct tsra_hsm_gen2_sqe_buf src;
	struct tsra_hsm_gen2_sqe_buf dst;
	union {
		u8 cmd_specific[64];
		struct tsra_hsm_gen2_secure secure;
	};
};

static_assert(sizeof(struct tsra_hsm_gen2_sqe) == TSRA_HSM_GEN2_SQE_SZ);
static_assert(__builtin_offsetof(struct tsra_hsm_gen2_sqe, oob_prp) == 8);
static_assert(__builtin_offsetof(struct tsra_hsm_gen2_sqe, oob_len) == 16);
static_assert(__builtin_offsetof(struct tsra_hsm_gen2_sqe, secure.frame_id) == 64);
static_assert(__builtin_offsetof(struct tsra_hsm_gen2_sqe, secure.tag) == 76);
static_assert(__builtin_offsetof(struct tsra_hsm_gen2_sqe, secure.iv) == 92);
static_assert(__builtin_offsetof(struct tsra_hsm_gen2_sqe, secure.aad_length) == 104);

struct __packed tsra_hsm_gen2_cqe {
	u8 op; /* TSRA_HSM_GEN2_OP_*, echoed from the SQE */
	u8 hint;
	u16 cmd_id;
	u8 cmd_specific[28];
	u32 rsvd1[3];
	u32 out_data_length;
	u32 rsvd2[2];
	u16 sq_head;
	u16 sq_id;
	u16 err;
	union {
		u16 val;
		struct {
			u16 phase : 1;
			u16 rsvd : 7;
			u16 sts : 8;
		} fld;
	} ph_sts;
};

static_assert(sizeof(struct tsra_hsm_gen2_cqe) == TSRA_HSM_GEN2_CQE_SZ);
static_assert(__builtin_offsetof(struct tsra_hsm_gen2_cqe, cmd_specific) == 4);
static_assert(__builtin_offsetof(struct tsra_hsm_gen2_cqe, out_data_length) == 44);

/*
 * tsra_fw_hsm_io::{duo,validate}: OOB is a 4K-aligned array of indexed
 * NVMe Data Block descriptors, not the legacy array of SGL segment pointers.
 */
struct __packed tsra_hsm_gen2_oob_desc {
	u64 addr;
	u32 len;
	u8 reserved[3];
	u8 type;
};

static_assert(sizeof(struct tsra_hsm_gen2_oob_desc) == 16);

/*
 * Guest-driver/cloud-hypervisor private extension: real Duo/Gen2
 * hardware firmware does not read this bit (it determines each OOB
 * item's direction from the decoded TBOR command's own in_index/
 * out_index instead) and the real NVMe spec does not define any
 * meaning for these bytes, so repurposing one of them here does not
 * risk colliding with real-hardware-validated fields. Set in
 * `reserved[0]` (not the NVMe-spec-shaped `type` byte above, whose Sub
 * Type bits real hardware firmware may validate as must-be-zero) to
 * tell a vsock-backed cloud-hypervisor device (tsra2sock) that this
 * item is device-written (an output buffer) rather than device-read
 * (an input buffer, the default when this bit is left clear - also the
 * implicit behavior seen by any guest-driver build that predates this
 * bit's introduction).
 */
#define TSRA_HSM_GEN2_OOB_DESC_DEV_WRITE 0x01

static inline int tsra_hsm_gen2_set_oob(
	struct tsra_hsm_gen2_sqe *sqe, u64 addr, u32 count)
{
	if (!addr || (addr & 4095) || !count ||
	    count > TSRA_MAX_DATA_XFER_BUFFERS)
		return -1;
	sqe->oob_prp = addr;
	sqe->oob_len = count * sizeof(struct tsra_hsm_gen2_oob_desc);
	return 0;
}

static inline void tsra_hsm_gen2_set_transport(
	struct tsra_hsm_gen2_sqe *sqe,
	const struct tsra_tbor_transport *transport)
{
	sqe->op = transport->op;
	sqe->secure.frame_id = transport->frame_id;
	sqe->secure.key_index = transport->key_index;
	sqe->secure.aad_length = transport->aad_length;
	memcpy(sqe->secure.tag, transport->tag, 16);
	memcpy(sqe->secure.iv, transport->iv, 12);
}

static inline void tsra_hsm_gen2_get_transport(
	const struct tsra_hsm_gen2_cqe *cqe,
	struct tsra_tbor_transport *transport)
{
	memcpy(transport->tag, cqe->cmd_specific, 16);
	memcpy(transport->iv, cqe->cmd_specific + 16, 12);
	transport->error = cqe->err;
}

#endif // _LINUX_TSRA_HSM_GEN2_H
