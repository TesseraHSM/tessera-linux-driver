// SPDX-License-Identifier: GPL-2.0-or-later

#include "tsra_errors.h"
#include "tsra_hsm_dev.h"
#include "tsra.h"
#include "tsra_hsm_dev_ioctl.h"
#include "tsra_aes_dev_ioctl.h"
#include "tsra_hsm_cmd.h"
#include "tsra_abort.h"
#include "tsra_dma_io.h"

#include <linux/capability.h>
#include <linux/idr.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/vmalloc.h>
#include <linux/moduleparam.h>
#include <linux/version.h>

#define TSRA_HSM_DEV_COUNT (16 * 65)
static DEFINE_IDA(tsra_hsm_dev_ida);

static struct class *tsra_hsm_dev_class;
static unsigned int tsra_hsm_dev_major;

static void tsra_hsm_close_sessions(struct tsra_hsm_fd_ctxt *ctxt)
{
	/* walk through all open sessions and close them */
	int i;

	/*
	 * We need this check here becuase while the IOs are
	 * running the controller may hit level two abort.
	 * If the level two abort fails, we cannot recover from it.
	 *
	 */
	if (!TSRA_CTRL_ST_ISRDY(ctxt->hsm->ctrl)) {
		TSRA_DEV_LOG_ERROR(
			&ctxt->hsm->pdev->dev,
			"[%s: !!ERROR!! Should Never Happen] Device Is Not Ready.Close Session Returning Without Closing Sessions\n",
			__func__);

		return;
	}

	for (i = 0; i < TSRA_MAX_SESSIONS_PER_FD; i++) {
		if (ctxt->sessions[i].valid) {
			tsra_hsm_force_close_session(ctxt->hsm,
						     ctxt->sessions[i].id);
			ctxt->sessions[i].valid = 0;
			ctxt->sessions[i].id = 0;
			ctxt->sessions[i].short_app_id = 0;
			ctxt->sessions[i].short_app_id_is_valid = 0;
		}
	}
}

static void tsra_hsm_fill_error_sts(struct tsra_hsm *hsm,
				    struct tsra_cp_generic_cmd *cmd,
				    u32 hsm_cmd_sts)
{
	u32 status_code = 0;

	switch (hsm_cmd_sts) {
	case TSRA_IOQ_CMD_STS_ABORTED:
	case TSRA_IOQ_CMD_STS_QDISABLED: {
		status_code = GENERATE_STATUS_CODE(TSRA_STS_SRC_ABORT,
						   TSRA_ABORT_CMD_ABORTED);
		break;
	}

	case TSRA_IOQ_CMD_STS_ABORT_IN_PROGRESS: {
		status_code = GENERATE_STATUS_CODE(TSRA_STS_SRC_ABORT,
						   TSRA_ABORT_IN_PROGRESS);
		break;
	}

	case TSRA_CTRL_NOT_READY:
	case TSRA_IOQ_CMD_STS_QSELECT_FAILED: {
		status_code = GENERATE_STATUS_CODE(
			TSRA_STS_SRC_ABORT,
			TSRA_CP_GENERIC_IOCTL_DEVICE_ERROR);
		break;
	}

	default:
		return; // Return without modifying the status code.

	} //switch

	cmd->out.u.generic.ioctl_extended_status = status_code;
}

/**
 * tsra_hsm_dump_data_xfer_sqe
 * Dumps the SQE and associated metadata buffer for CP_CMD_SET_DATA_XFER commands.
 * This function is for testing and debugging purposes only and can be easily removed later.
 *
 * Parameters:
 *	hsm: Pointer to the HSM device structure
 *	sqe: Pointer to the Submission Queue Entry to dump
 *	src_data: Pointer to the source data union containing metadata address
 */
# if 0
static void tsra_hsm_dump_data_xfer_sqe(
	struct tsra_hsm *hsm,
	struct tsra_hsm_cmd_generic_sqe *sqe,
	union tsra_hsm_generic_cmd_sqe_src_data *src_data)
{
	int i;
	struct tsra_hsm_data_xfer_metadata *metadata = NULL;
	unsigned long virt_addr;

	if (!hsm || !sqe || !src_data) {
		pr_err("tsra_hsm_dump_data_xfer_sqe: Invalid parameters\n");
		return;
	}

	TSRA_LOG_DEBUG("=== DATA XFER SQE DUMP START ===\n");

	/* Dump SQE fields */
	TSRA_LOG_DEBUG("SQE Fields:\n");
	TSRA_LOG_DEBUG("  Opcode (opc): 0x%x\n", sqe->opc);
	TSRA_LOG_DEBUG("  Command Set (set): 0x%x\n", sqe->set);
	TSRA_LOG_DEBUG("  PSDT: 0x%x\n", sqe->psdt);
	TSRA_LOG_DEBUG("  Command ID (cid): 0x%x\n", sqe->cid);
	TSRA_LOG_DEBUG("  Source Length (src_len): 0x%x\n", sqe->src_len);
	TSRA_LOG_DEBUG("  Destination Length (dst_len): 0x%x\n", sqe->dst_len);
	TSRA_LOG_DEBUG("  Source PRP First: 0x%llx\n", sqe->src.prp.fst);
	TSRA_LOG_DEBUG("  Source PRP Second: 0x%llx\n", sqe->src.prp.snd);
	TSRA_LOG_DEBUG("  Destination PRP First: 0x%llx\n", sqe->dst.prp.fst);
	TSRA_LOG_DEBUG("  Destination PRP Second: 0x%llx\n", sqe->dst.prp.snd);

	/* Dump source data fields */
	TSRA_LOG_DEBUG("SQE Source Data Fields:\n");
	TSRA_LOG_DEBUG("  Session Control Flags: 0x%x\n",
			 src_data->metadata_with_session.session_ctrl_flags.opcode);
	TSRA_LOG_DEBUG("  Session ID: 0x%x\n",
			 src_data->metadata_with_session.session_id);
	TSRA_LOG_DEBUG("  Metadata Page Address (PA): 0x%llx\n",
			 src_data->metadata_with_session.metadata_page_addr);
	TSRA_LOG_DEBUG("  Metadata Size: %u\n",
			 src_data->metadata_with_session.metadata_size);

	/* Try to map and dump metadata buffer */
	if (src_data->metadata_with_session.metadata_page_addr != 0) {
		u32 buffer_count =
			src_data->metadata_with_session.metadata_size /
			sizeof(struct tsra_dma_io_sgl_desc);

		virt_addr = (unsigned long)phys_to_virt(
			src_data->metadata_with_session.metadata_page_addr);
		metadata = (struct tsra_hsm_data_xfer_metadata *)virt_addr;

		TSRA_LOG_DEBUG("\nMetadata Buffer Contents:\n");
		TSRA_LOG_DEBUG("  Buffer Count: %u\n", buffer_count);

		if (buffer_count > TSRA_MAX_DATA_XFER_DEVICE_BUFFERS) {
			TSRA_LOG_DEBUG(
				"  WARNING: Buffer count (%u) exceeds maximum (%u)\n",
				buffer_count,
				TSRA_MAX_DATA_XFER_DEVICE_BUFFERS);
		}

		for (i = 0; i < buffer_count &&
		     i < TSRA_MAX_DATA_XFER_DEVICE_BUFFERS; i++) {
			TSRA_LOG_DEBUG("  Buffer[%d]:\n", i);
			TSRA_LOG_DEBUG("    SGL Desc Len: 0x%x (%u bytes)\n",
					 metadata->sgl_desc_first[i].len,
					 metadata->sgl_desc_first[i].len);
			TSRA_LOG_DEBUG("    SGL Desc Type: 0x%x\n",
					 metadata->sgl_desc_first[i].desc_type);
			TSRA_LOG_DEBUG("    HW SGL Memory Address (PA): 0x%llx\n",
					 metadata->sgl_desc_first[i].addr);
		}
	} else {
		TSRA_LOG_DEBUG("  Metadata Page Address is NULL\n");
	}

	TSRA_LOG_DEBUG("=== DATA XFER SQE DUMP END ===\n");
}
#endif 

static int tsra_hsm_passthrough_cmd(
	struct tsra_hsm *hsm, const __u16 opc, const __u16 cmdset,
	const __u8 psdt, dma_addr_t src_buf_first_4K_pa,
	dma_addr_t src_buf_second_4K_pa, const __u32 src_buf_length,
	dma_addr_t dst_buf_first_4K_pa, dma_addr_t dst_buf_second_4K_pa,
	const __u32 dst_buf_length,
	union tsra_hsm_generic_cmd_sqe_src_data *src_data,
	struct tsra_hsm_cmd_generic_cqe *cqe, int *cpl_sts,
	struct tsra_tbor_transport *transport)
{
	struct tsra_hsm_generic_cmd hsm_generic_cmd;
	int err;

	*cpl_sts = TSRA_IOQ_CMD_STS_SUCCESS;
	memset(&hsm_generic_cmd, 0, sizeof(hsm_generic_cmd));
	hsm_generic_cmd.tag = -1;
	init_completion(&hsm_generic_cmd.cmpl);
	hsm_generic_cmd.completion_status = TSRA_IOQ_CMD_STS_UNDEFINED;
	hsm_generic_cmd.transport = transport;

	hsm_generic_cmd.sqe.psdt = (psdt & 0x3);
	hsm_generic_cmd.sqe.set = (cmdset & 0xf);
	hsm_generic_cmd.sqe.opc = (opc & 0x3ff);

	hsm_generic_cmd.sqe.src_data = *src_data;

	hsm_generic_cmd.sqe.src_len = src_buf_length;
	hsm_generic_cmd.sqe.dst_len = dst_buf_length;

	hsm_generic_cmd.sqe.src.prp.fst = src_buf_first_4K_pa;
	hsm_generic_cmd.sqe.src.prp.snd = src_buf_second_4K_pa;

	hsm_generic_cmd.sqe.dst.prp.fst = dst_buf_first_4K_pa;
	hsm_generic_cmd.sqe.dst.prp.snd = dst_buf_second_4K_pa;

	err = tsra_hsm_generic_cmd_process(hsm, &hsm_generic_cmd);

	// Return a copy of the cqe if the caller asked for it
	// The cqe has all the information that is needed
	if (cqe)
		*cqe = hsm_generic_cmd.cqe;

	*cpl_sts = hsm_generic_cmd.completion_status;
	return err;
}

/**
 * tsra_hsm_force_close_session
 * Function to forcibly close a session.
 * Since forcibly closing a session can cause application
 * problems (sessions are owned by applications), this function
 * should only be used when the application has ended without closing
 * sessions
 *
 * Uses a new opcode (HSM cmdset) encoded within the
 * same cmdset.
 */
void tsra_hsm_force_close_session(struct tsra_hsm *hsm,
				    const u16 session_id)
{
	union tsra_hsm_generic_cmd_sqe_src_data src_data;
	u32 cpl_sts_out = 0;

	memset(&src_data, 0, sizeof(src_data));
	src_data.session_data.session_id = session_id;
	src_data.session_data.session_ctrl_flags.opcode =
		TSRA_OPCODE_FLOW_CLOSE_SESSION;
	src_data.session_data.session_ctrl_flags.in_session_cmd = 1;

	/*
	 * NOTE: abort_mutex must NOT be held across the blocking passthrough
	 * below. If the command times out, tsra_hsm_generic_cmd_process()
	 * calls tsra_abort(), which acquires abort_mutex itself. As that
	 * mutex is non-recursive, holding it here deadlocks this thread
	 * against itself (observed after a TDISP StopInterface disables the
	 * VF's SQ: the FLUSH_SESSION SQE is never fetched, so no CQE ever
	 * arrives and the timeout path is guaranteed to run).
	 * The mutex is only needed to serialise the session_flush_cnt update.
	 */
	(void)tsra_hsm_passthrough_cmd(hsm, TSRA_HSM_FLUSH_SESSION_OPCODE,
					 CP_CMD_SESSION_GENERIC, 0, 0, 0, 0, 0,
					 0, 0, &src_data, NULL, &cpl_sts_out, NULL);

	mutex_lock(&hsm->ctrl->abort_mutex);
	hsm->ctrl->session_flush_cnt += 1;
	mutex_unlock(&hsm->ctrl->abort_mutex);
	/* no need for the cqe contents */
}

/*
 * tsra_hsm_process_session_in_cmd_completion
 *  Process session information that is returned in the completion
 *  of a command (cqe).
 *
 *  Note device side logic may not have the capability to validate sessions
 *  in which case the version in the cqe should be earlier versions
 *
 * Parameters :
 *	ctxt (Context associated with a file handle on which the ioctl was sent)
 *	src_data ---> The 20 bytes of data that was associated with the command
 *	cqe --> The whole CQE that is associated with the command
 *
 * If opcode is open session
 *   store the session id received in the response (cqe) in the session slot
 *   in the array. We did verify that we had an open slot before sending the
 *   request to the device so this should not fail.
 *
 * If opcode is close session
 *  Whether the CQE status is success or failure, if the safe to close session bit
 *  is set to 1, close the session. Otherwise, the session is not closed.
 *
 * If opcode is in session there is nothing to do.
 *   When the request was sent, we did verify that the session was valid so
 *   the response does not require any further processing.
 */
static void tsra_hsm_process_session_in_cmd_completion(
	struct tsra_hsm_fd_ctxt *ctxt,
	union tsra_hsm_generic_cmd_sqe_src_data *src_data,
	struct tsra_hsm_cmd_generic_cqe *cqe)
{
	int i;
	u8 session_found = 0;

	/*
	 * Gen2 completions echo back neither the opcode nor any session
	 * control flags (see tsra_hsm_ioq_ops_gen2_cqe_fixup(): the whole
	 * cqe is memset to 0 before only byte_count/sqhd/sqid/cid/psf are
	 * filled in), so none of the opcode/flag matching below applies to
	 * Gen2. We do, however, always know the session id for
	 * close/in-session requests from src_data (the request itself), so
	 * use that plus the completion status to keep ctxt->sessions[] in
	 * sync with the lazy registration done in
	 * tsra_hsm_validate_session_in_ioctl_cmd().
	 */
	if (ctxt->hsm->ctrl->layout->hsm_gen2) {
		if (src_data->session_data.session_ctrl_flags.opcode ==
			    TSRA_OPCODE_FLOW_CLOSE_SESSION &&
		    cqe->psf.fld.sc == 0) {
			for (i = 0; i < TSRA_MAX_SESSIONS_PER_FD; i++) {
				if (ctxt->sessions[i].valid &&
				    ctxt->sessions[i].id ==
					    src_data->session_data
						    .session_id) {
					ctxt->sessions[i].valid = 0;
					ctxt->sessions[i].id = (u16)-1;
					ctxt->sessions[i]
						.short_app_id_is_valid = false;
					ctxt->sessions[i].short_app_id =
						(u8)-1;
					break;
				}
			}
		}
		return;
	}

	if (cqe->psf.fld.sc) {
		TSRA_DEV_LOG_ERROR(
			ctxt->hsm->cdev_dev,
			"[%s:ERROR: ctxt:%p] Processing session information in CQE. opcode[%d] completion status is failure[0x%x]\n",
			__func__, ctxt,
			src_data->session_data.session_ctrl_flags.opcode,
			cqe->psf.fld.sc);

		/*
		 * if opcode is close session and safe to close session is 1, then close the session
		 */
		if (cqe->cqe_data.session_data.session_ctrl_flags
			    .in_session_cmd &&
		    (src_data->session_data.session_ctrl_flags.opcode ==
		     TSRA_OPCODE_FLOW_CLOSE_SESSION)) {
			for (i = 0; i < TSRA_MAX_SESSIONS_PER_FD; i++) {
				if (ctxt->sessions[i].valid &&
				    ctxt->sessions[i].id ==
					    src_data->session_data.session_id &&
				    cqe->cqe_data.session_data
					    .session_ctrl_flags
					    .safe_to_close_session) {
					ctxt->sessions[i].valid = 0;
					ctxt->sessions[i].id = (u16)-1;
					ctxt->sessions[i].short_app_id_is_valid =
						false;
					ctxt->sessions[i].short_app_id = (u8)-1;
				}
			}
		}
		return;
	}

	/*
	 * Per session handling design, opcode in completion must be the same
	 * as the opcode in the submission
	 */
	if (cqe->cqe_data.session_data.session_ctrl_flags.opcode !=
	    src_data->session_data.session_ctrl_flags.opcode) {
		TSRA_DEV_LOG_ERROR(
			ctxt->hsm->cdev_dev,
			"[%s:ERROR:ctxt:%p] Processing session information in CQE. opcode[%d] in completion does not match in sqe[%d]\n",
			__func__, ctxt,
			cqe->cqe_data.session_data.session_ctrl_flags.opcode,
			src_data->session_data.session_ctrl_flags.opcode);
		return;
	}

	if (cqe->cqe_data.session_data.session_ctrl_flags.in_session_cmd) {
		switch (src_data->session_data.session_ctrl_flags.opcode) {
		case TSRA_OPCODE_FLOW_OPEN_SESSION:
			/*
			 * Need to store this new session in our array of sessions
			 * Before sending the command to the device, we did verify that
			 * we had an open slot.
			 */
			for (i = 0; i < TSRA_MAX_SESSIONS_PER_FD; i++) {
				if (false == ctxt->sessions[i].valid) {
					ctxt->sessions[i].valid = true;
					ctxt->sessions[i].id =
						cqe->cqe_data.session_data
							.session_id;

					/* If the CQE contains a valid short app id
					 *  save that away.
					 *  We will use the short app id in the
					 *  fast path(aes)
					 */
					if (cqe->cqe_data.session_data
						    .session_ctrl_flags
						    .short_app_id_is_valid) {
						ctxt->sessions[i].short_app_id =
							cqe->cqe_data
								.session_data
								.short_app_id;
						ctxt->sessions[i]
							.short_app_id_is_valid =
							true;
					}
					break;
				}
			}

			if (i == TSRA_MAX_SESSIONS_PER_FD) {
				TSRA_DEV_LOG_ERROR(
					ctxt->hsm->cdev_dev,
					"[%s:ERROR ctxt:%p] Processing session information in CQE. Opening session. New session[%d] received but no space available. Max[%d]\n",
					__func__, ctxt,
					cqe->cqe_data.session_data.session_id,
					TSRA_MAX_SESSIONS_PER_FD);
			}
			break;

		case TSRA_OPCODE_FLOW_CLOSE_SESSION:
			/*
			 * Free up the space for this session since
			 * it is closed on the device
			 */
			for (i = 0; i < TSRA_MAX_SESSIONS_PER_FD; i++) {
				if (ctxt->sessions[i].valid &&
				    ctxt->sessions[i].id ==
					    src_data->session_data.session_id &&
				    cqe->cqe_data.session_data
					    .session_ctrl_flags
					    .safe_to_close_session) {
					ctxt->sessions[i].valid = 0;
					ctxt->sessions[i].id = (u16)-1;
					ctxt->sessions[i].short_app_id_is_valid =
						false;
					ctxt->sessions[i].short_app_id = (u8)-1;
					session_found = 1;
					break;
				}
			}

			if (!session_found) {
				TSRA_DEV_LOG_ERROR(
					ctxt->hsm->cdev_dev,
					"[%s:ERROR ctxt:%p] Processing session information in CQE. Closing session[%d]. Command sent to device but session not found in slot. Maxslots=%d\n",
					__func__, ctxt,
					src_data->session_data.session_id,
					TSRA_MAX_SESSIONS_PER_FD);
			}
			break;
		}
	}
}

/*
 * Function :- tsra_hsm_validate_session_in_ioctl_cmd
 * Driver received an ioctl with the opcode and session
 * We need to do further processing before queueing the SQE
 * to the device.
 *
 * Returns a non-zero value to indicate failure if any validation
 * fails else returns 0
 *
 * Validation details
 *  In open session, verify we have space to store session coming back
 *  In close session and in session opcodes, verify we have an existing
 *  session id and that the session id in the request matches this session
 *  id
 */
static int tsra_hsm_validate_session_in_ioctl_cmd(
	struct tsra_hsm_fd_ctxt *ctxt, struct tsra_cp_generic_cmd *cmd,
	union tsra_hsm_generic_cmd_sqe_src_data *src_data)
{
	u8 session_ctrl_opcode =
		cmd->in.u.session_data.session_control_flags.u.opcode;
	/*
	 * Devices with Gen2 completions do not report sessions, so the driver
	 * cannot track them and leaves session validation to the device.
	 */
	bool track_sessions = !ctxt->hsm->ctrl->layout->hsm_gen2;
	int i;
	u8 free_slot_found = 0;
	u8 session_found = 0;

	if (!TSRA_IOCTL_OPCODE_SESSION_VALID(session_ctrl_opcode)) {
		TSRA_DEV_LOG_ERROR(
			ctxt->hsm->cdev_dev,
			"[%s:ERROR ctxt:%p] Ioctl buffer validation failed. Opcode provided=%d in ioctl is not valid\n",
			__func__, ctxt, session_ctrl_opcode);
		cmd->out.u.generic.ioctl_extended_status =
			TSRA_CP_GENERIC_IOCTL_INVALID_SESSION_OPCODE;
		return -EINVAL;
	}

	/*
	 * If the application is trying to close a session or perform
	 * an insession command, check that a session is already opened
	 */
	if (track_sessions &&
	    ((session_ctrl_opcode == TSRA_OPCODE_FLOW_CLOSE_SESSION) ||
	     (session_ctrl_opcode == TSRA_OPCODE_FLOW_IN_SESSION))) {
		for (i = 0; i < TSRA_MAX_SESSIONS_PER_FD; i++) {
			if (ctxt->sessions[i].valid) {
				session_found = 1;
				break;
			}
		}
		if (!session_found) {
			TSRA_DEV_LOG_ERROR(
				ctxt->hsm->cdev_dev,
				"[%s:ERROR ctxt:%p] Ioctl buffer validation failed. opcode[%d] No open session found in file handle context\n",
				__func__, ctxt, session_ctrl_opcode);
			cmd->out.u.generic.ioctl_extended_status =
				TSRA_CP_GENERIC_IOCTL_NO_EXISTING_SESSION;
			return -EINVAL;
		}

		if (cmd->in.u.session_data.session_control_flags.u
			    .session_id_is_valid) {
			if (ctxt->sessions[i].id !=
			    cmd->in.u.session_data.session_id) {
				TSRA_DEV_LOG_ERROR(
					ctxt->hsm->cdev_dev,
					"[%s:ERROR ctxt:%p] Ioctl buffer validation failed. Existing session id=%d does not match id in request[%d]\n",
					__func__, ctxt, ctxt->sessions[i].id,
					cmd->in.u.session_data.session_id);
				cmd->out.u.generic.ioctl_extended_status =
					TSRA_CP_GENERIC_IOCTL_SESSION_ID_MISMATCH;
				return -EINVAL;
			}
		} else {
			TSRA_DEV_LOG_ERROR(
				ctxt->hsm->cdev_dev,
				"[%s:ERROR ctxt:%p] Ioctl buffer validation failed. opcode[%d] Caller trying to close a non-present session\n",
				__func__, ctxt, session_ctrl_opcode);
			cmd->out.u.generic.ioctl_extended_status =
				TSRA_CP_GENERIC_IOCTL_SESSION_ID_MISMATCH;
			return -EINVAL;
		}
	}

	/*
	 * Gen2 lazy session registration.
	 *
	 * Gen2's OPEN_SESSION completion cannot carry the newly assigned
	 * session id (the Gen2 CQE has no session_id field; the id only
	 * exists inside the TBOR-encrypted response payload the kernel
	 * never parses), so ctxt->sessions[] is never populated at OPEN
	 * time for Gen2 and the block above is skipped entirely
	 * (track_sessions is false).
	 *
	 * However every CLOSE_SESSION/IN_SESSION request *does* carry a
	 * real, caller-known session id in cleartext in the raw ioctl
	 * (firmware needs it unsealed to look up the session key). Use
	 * that to lazily record the session the first time we see it
	 * referenced, so ctxt->sessions[] stays populated enough for
	 * tsra_hsm_close_sessions() to force-close it on fd release if the
	 * caller never explicitly closes it.
	 */
	if (!track_sessions &&
	    ((session_ctrl_opcode == TSRA_OPCODE_FLOW_CLOSE_SESSION) ||
	     (session_ctrl_opcode == TSRA_OPCODE_FLOW_IN_SESSION))) {
		if (!cmd->in.u.session_data.session_control_flags.u
			     .session_id_is_valid) {
			TSRA_DEV_LOG_ERROR(
				ctxt->hsm->cdev_dev,
				"[%s:ERROR ctxt:%p] Ioctl buffer validation failed. opcode[%d] Caller trying to close a non-present session\n",
				__func__, ctxt, session_ctrl_opcode);
			cmd->out.u.generic.ioctl_extended_status =
				TSRA_CP_GENERIC_IOCTL_SESSION_ID_MISMATCH;
			return -EINVAL;
		}

		session_found = 0;
		for (i = 0; i < TSRA_MAX_SESSIONS_PER_FD; i++) {
			if (ctxt->sessions[i].valid &&
			    ctxt->sessions[i].id ==
				    cmd->in.u.session_data.session_id) {
				session_found = 1;
				break;
			}
		}

		if (!session_found) {
			for (i = 0; i < TSRA_MAX_SESSIONS_PER_FD; i++) {
				if (!ctxt->sessions[i].valid) {
					ctxt->sessions[i].valid = true;
					ctxt->sessions[i].id =
						cmd->in.u.session_data
							.session_id;
					ctxt->sessions[i]
						.short_app_id_is_valid = false;
					session_found = 1;
					break;
				}
			}

			if (!session_found) {
				TSRA_DEV_LOG_ERROR(
					ctxt->hsm->cdev_dev,
					"[%s:ERROR ctxt:%p] Ioctl buffer validation failed. opcode[%d] No space to lazily track gen2 session[%d]. Max[%d]\n",
					__func__, ctxt, session_ctrl_opcode,
					cmd->in.u.session_data.session_id,
					TSRA_MAX_SESSIONS_PER_FD);
				cmd->out.u.generic.ioctl_extended_status =
					TSRA_CP_GENERIC_IOCTL_OPEN_SESSION_SESSION_LIMIT_REACHED;
				return -EINVAL;
			}
		}
	}

	/* if opcode is open session, ensure we have space in our slots to store a new session.
	 *  It may fail on the other end but we do not submit to device if we do not have space
	 */
	if (track_sessions &&
	    session_ctrl_opcode == TSRA_OPCODE_FLOW_OPEN_SESSION) {
		for (i = 0; i < TSRA_MAX_SESSIONS_PER_FD; i++) {
			if (ctxt->sessions[i].valid == 0) {
				free_slot_found = 1;
				break;
			}
		}

		if (free_slot_found == 0) {
			TSRA_DEV_LOG_ERROR(
				ctxt->hsm->cdev_dev,
				"[%s:ERROR ctxt:%p] Ioctl buffer validation failed. A new session is being opened but reached the maximum # of open sessions[%d]\n",
				__func__, ctxt, TSRA_MAX_SESSIONS_PER_FD);

			cmd->out.u.generic.ioctl_extended_status =
				TSRA_CP_GENERIC_IOCTL_OPEN_SESSION_SESSION_LIMIT_REACHED;
			return -EINVAL;
		}
	}

	if (!cmd->in.src_buf && cmd->in.src_length) {
		TSRA_DEV_LOG_ERROR(
			ctxt->hsm->cdev_dev,
			"[%s:ERROR Invalid Source Buffer and Length[buff->%p:len->%d]\n",
			__func__, cmd->in.src_buf, cmd->in.src_length);

		cmd->out.u.generic.ioctl_extended_status =
			TSRA_CP_GENERIC_IOCTL_INVALID_INPUT_BUFFER;
		return -EINVAL;
	}

	if (!access_ok(cmd->in.src_buf, cmd->in.src_length)) {
		TSRA_DEV_LOG_ERROR(
			ctxt->hsm->cdev_dev,
			"[%s:ERROR  Source Buffer Does Not Have read Access [buff->%p:len->%d]\n",
			__func__, cmd->in.src_buf, cmd->in.src_length);

		cmd->out.u.generic.ioctl_extended_status =
			TSRA_CP_GENERIC_IOCTL_INVALID_INPUT_BUFFER;

		return -EINVAL;
	}

	if (!cmd->in.dst_buf && cmd->in.dst_length) {
		TSRA_DEV_LOG_ERROR(
			ctxt->hsm->cdev_dev,
			"[%s:ERROR Invalid Dest Buffer and Length[buff->%p:len->%d]\n",
			__func__, cmd->in.dst_buf, cmd->in.dst_length);

		cmd->out.u.generic.ioctl_extended_status =
			TSRA_CP_GENERIC_IOCTL_INVALID_OUTPUT_BUFFER;
		return -EINVAL;
	}

	if (!access_ok(cmd->in.dst_buf, cmd->in.dst_length)) {
		TSRA_DEV_LOG_ERROR(
			ctxt->hsm->cdev_dev,
			"[%s:ERROR  Destination Buffer Does Not Have Write Access [buff->%p:len->%d]\n",
			__func__, cmd->in.dst_buf, cmd->in.dst_length);

		cmd->out.u.generic.ioctl_extended_status =
			TSRA_CP_GENERIC_IOCTL_INVALID_OUTPUT_BUFFER;

		return -EINVAL;
	}

	// Done with checks. Translate from user buffer to
	// sqe src_data field.
	// advertise as supporting version of sqe carrying session information
	// until it gets turned off
	//
	/*
	 * Note about the following code
	 * open session does not carry any session id in its command.
	 * But there is a specific test in open_app_session_with_invalid
	 * session that provides a session id in the open and expects that
	 * to fail at the device. So we have to support it
	 */

	src_data->session_data.session_ctrl_flags.opcode = session_ctrl_opcode;
	if ((session_ctrl_opcode == TSRA_OPCODE_FLOW_CLOSE_SESSION) ||
	    (session_ctrl_opcode == TSRA_OPCODE_FLOW_IN_SESSION) ||
	    (session_ctrl_opcode == TSRA_OPCODE_FLOW_OPEN_SESSION)) {
		if (cmd->in.u.session_data.session_control_flags.u
			    .session_id_is_valid)
			src_data->session_data.session_ctrl_flags
				.in_session_cmd = 1;
		src_data->session_data.session_id =
			cmd->in.u.session_data.session_id;
	}

	return 0;
}

/**
 * tsra_ioctl_hsm_free_dma_buffer_pools
 * Function to free DMA buffer pools for user source and
 * destination buffers allocated during processing of a
 * command.
 *
 * Takes the VA and PA of the 2 4K buffers of the user source
 * and destination buffers.
 *
 *
 * Parameters
 * hsm
 * src_first_4K_va and src_first_4K_pa are the kernel va and
 * device va of the first 4K buffer for user source buffer
 *
 * src_second_4K_va and src_second_4K_va are the kernel va and
 * device va of the 2nd 4k buffer for source buffer
 *
 * dst_first_4K_va and dst_first_4K_pa are the kernel va and
 * device va of the first 4K buffer for user destination buffer
 *
 * dst_second_4K_va and dst_second_4K_va are the kernel va and
 * device va of the 2nd 4k buffer for user destination buffer
 *
 * Return value None
 */

static void tsra_ioctl_hsm_free_dma_buffer_pools(
	struct tsra_hsm *hsm, void *src_first_4K_va,
	dma_addr_t src_first_4K_pa, void *src_second_4K_va,
	dma_addr_t src_second_4K_pa, void *dst_first_4K_va,
	dma_addr_t dst_first_4K_pa, void *dst_second_4K_va,
	dma_addr_t dst_second_4K_pa)
{
	if (src_first_4K_va && src_first_4K_pa)
		dma_pool_free(hsm->page_pool, src_first_4K_va, src_first_4K_pa);

	if (src_second_4K_va && src_second_4K_pa)
		dma_pool_free(hsm->page_pool, src_second_4K_va,
			      src_second_4K_pa);

	if (dst_first_4K_va && dst_first_4K_pa)
		dma_pool_free(hsm->page_pool, dst_first_4K_va, dst_first_4K_pa);

	if (dst_second_4K_va && dst_second_4K_pa)
		dma_pool_free(hsm->page_pool, dst_second_4K_va,
			      dst_second_4K_pa);
}

/**
 * Function :- tsra_ioctl_hsm_copy_user_buffers_to_dma_pool
 * This function takes a user ioctl command argument for the HSM
 * generic command and creates kernel buffers to act as bounce
 * buffers for both source and destination.
 *
 * Once the buffers are created, this function also copies from
 * user provided source buffer to the kernel source buffer.
 *
 * If this function fails in creating the dma buffer pools or
 * in copying user buffers to dma buffer pools, a non-zero value
 * is returned. On success, this function returns 0.
 *
 * Caller must make sure to free the dma buffer pools on a success from
 * this function. If function returns failure, any DMA buffers created
 * are freed up.
 *
 * Caller should ensure that user source buffer is no longer than 8K
 * in length (virtually contiguous)
 *
 * Parameters:
 * hsm
 * user_generic_cmd (Ioctl buffer)
 * src_first_4K_va and src_first_4K_pa are the va and pa returned from
 *   this function on a success. PA is the device logical address and
 *   VA is the kernel virtual address for the first 4K buffer for the
 *   source bounce buffer.
 *
 * src_second_4K_va and src_second_4K_pa are the va and pa returned from
 *   this function on a success. PA is the device logical address and
 *   VA is the kernel va for the second 4K buffer for the source bounce
 *   buffer
 *
 * dst_first_4K_va and dst_first_4K_pa are the va and pa returned from
 *   this function on a success. PA is the device logical address and
 *   VA is the kernel virtual address for the first 4K for the
 *   destination bounce buffer.
 *
 * dst_second_4K_va and dst_second_4K_pa are the va and pa returned from
 *   this function on a success. PA is the device logical address and
 *   VA is the kernel va for the second 4K buffer for the destination bounce
 *   buffer
 *
 * User source buffer (8K max length) is described in the ioctl buffer
 *
 * Returns 0 on success
 * Returns -ENOMEM if any of the buffers (DMA buffers) could not be
 * allocated
 * Returns -EINVAL if buffers could be allocated but copying from user
 * buffers to the DMA buffers did not succeed
 */

static int tsra_ioctl_hsm_copy_user_buffers_to_dma_pool(
	struct tsra_hsm *hsm, struct tsra_cp_generic_cmd *user_generic_cmd,
	void **src_first_4K_va, dma_addr_t *src_first_4K_pa,
	void **src_second_4K_va, dma_addr_t *src_second_4K_pa,
	void **dst_first_4K_va, dma_addr_t *dst_first_4K_pa,
	void **dst_second_4K_va, dma_addr_t *dst_second_4K_pa)
{
	int err = 0;
	__u32 rem;
	__u8 *user_src_buf;
	__u32 user_dst_buf_length, user_src_buf_length;

	user_src_buf = user_generic_cmd->in.src_buf;

	user_src_buf_length = user_generic_cmd->in.src_length;
	user_dst_buf_length = user_generic_cmd->in.dst_length;

	*src_first_4K_va = *src_second_4K_va = *dst_first_4K_va =
		*dst_second_4K_va = NULL;
	*src_first_4K_pa = *src_second_4K_pa = *dst_first_4K_pa =
		*dst_second_4K_pa = 0;
	/*
	 * Allocate DMA buffer pools for input buffer only if the buffer is
	 * non-zero in length
	 */
	if (user_src_buf_length) {
		*src_first_4K_va = dma_pool_alloc(hsm->page_pool, GFP_KERNEL,
						  src_first_4K_pa);
		if (!*src_first_4K_va) {
			TSRA_DEV_LOG_ERROR(
				hsm->cdev_dev,
				"[%s:ERROR] dma_pool_alloc failed for first 4k of input buffer\n",
				__func__);
			user_generic_cmd->out.u.generic.ioctl_extended_status =
				TSRA_CP_GENERIC_IOCTL_NO_MEMORY;
			return -ENOMEM;
		}

		if (user_src_buf_length > SZ_4K) {
			*src_second_4K_va = dma_pool_alloc(
				hsm->page_pool, GFP_KERNEL, src_second_4K_pa);
			if (!*src_second_4K_va) {
				TSRA_DEV_LOG_ERROR(
					hsm->cdev_dev,
					"[%s:ERROR] dma_pool_alloc failed for 2nd 4k of input buffer\n",
					__func__);
				err = -ENOMEM;
				user_generic_cmd->out.u.generic
					.ioctl_extended_status =
					TSRA_CP_GENERIC_IOCTL_NO_MEMORY;
				goto dma_pool_alloc_fail;
			}
		}
	}

	if (user_dst_buf_length) {
		*dst_first_4K_va = dma_pool_alloc(hsm->page_pool, GFP_KERNEL,
						  dst_first_4K_pa);
		if (!*dst_first_4K_va) {
			err = -ENOMEM;
			TSRA_DEV_LOG_ERROR(
				hsm->cdev_dev,
				"[%s:ERROR] dma_pool_alloc failed for first 4k of output buffer\n",
				__func__);
			user_generic_cmd->out.u.generic.ioctl_extended_status =
				TSRA_CP_GENERIC_IOCTL_NO_MEMORY;
			goto dma_pool_alloc_fail;
		}

		if (user_dst_buf_length > SZ_4K) {
			*dst_second_4K_va = dma_pool_alloc(
				hsm->page_pool, GFP_KERNEL, dst_second_4K_pa);
			if (!*dst_second_4K_va) {
				err = -ENOMEM;
				TSRA_DEV_LOG_ERROR(
					hsm->cdev_dev,
					"[%s:ERROR] dma_pool_alloc failed for second 4k of output buffer\n",
					__func__);
				user_generic_cmd->out.u.generic
					.ioctl_extended_status =
					TSRA_CP_GENERIC_IOCTL_NO_MEMORY;
				goto dma_pool_alloc_fail;
			}
		}
	}

	/*
	 * Copy from user buffer to our dma buffers keeping in mind
	 * that user buffer is at most 8k in length
	 */
	if (user_src_buf_length && user_src_buf) {
		if (user_src_buf_length > SZ_4K)
			rem = user_src_buf_length - SZ_4K;
		else
			rem = 0;

		if (copy_from_user(*src_first_4K_va,
				   (void __user *)user_src_buf,
				   (rem == 0) ? user_src_buf_length : SZ_4K)) {
			TSRA_DEV_LOG_ERROR(
				hsm->cdev_dev,
				"[%s:ERROR]. failure in copying first 4k of user buffer length=%d\n",
				__func__,
				(rem == 0) ? user_src_buf_length : SZ_4K);
			user_generic_cmd->out.u.generic.ioctl_extended_status =
				TSRA_CP_GENERIC_IOCTL_INVALID_INPUT_BUFFER;
			err = -EINVAL;
			goto dma_pool_alloc_fail;
		}

		if (rem) {
			if (copy_from_user(
				    *src_second_4K_va,
				    (void __user *)((u8 *)user_src_buf + SZ_4K),
				    rem)) {
				TSRA_DEV_LOG_ERROR(
					hsm->cdev_dev,
					"[%s:ERROR]. unable to copy 2nd 4K of user buffer length=%d\n",
					__func__, rem);
				user_generic_cmd->out.u.generic
					.ioctl_extended_status =
					TSRA_CP_GENERIC_IOCTL_INVALID_INPUT_BUFFER;
				err = -EINVAL;
				goto dma_pool_alloc_fail;
			}
		}
	}

	return 0;

dma_pool_alloc_fail:
	tsra_ioctl_hsm_free_dma_buffer_pools(
		hsm, *src_first_4K_va, *src_first_4K_pa, *src_second_4K_va,
		*src_second_4K_pa, *dst_first_4K_va, *dst_first_4K_pa,
		*dst_second_4K_va, *dst_second_4K_pa);

	return err;
}

/**
 * Function :- tsra_ioctl_hsm_copy_device_data_to_user_buffers
 * This function copies data back from the kernel destination bounce buffers
 * (2 4K) to the user destination buffer.
 * This function must ONLY be invoked after the command has completed at the device
 * and CQE has been received.
 *
 * hsm
 * user_generic_cmd : User ioctl buffer that contains the user destination buffer
 *   (virtual address)
 *
 * buf_first_4K_va and buf_second_4K_va are the kernel virtual addresses for the
 * kernel destination bounce buffers. It is assumed that the device data returned is
 * in these buffers.
 *
 * output_byte_count. Number of bytes to copy from kernel destination bounce buffers to
 * user destination buffer. Maximum value is 8k. Caller has to ensure that this value is
 * no greater than 4K.
 *
 * Returns 0 on success or a non-zero value on failure.
 */
static int tsra_ioctl_hsm_copy_device_data_to_user_buffers(
	struct tsra_hsm *hsm, struct tsra_cp_generic_cmd *user_generic_cmd,
	void *buf_first_4K_va, void *buf_second_4K_va, __u32 output_byte_count)
{
	__u32 rem;

	/* calculate if the # of bytes to be copied is
	 *  greater than 4K
	 */
	if (output_byte_count > SZ_4K)
		rem = output_byte_count - SZ_4K;
	else
		rem = 0;

	if (output_byte_count && user_generic_cmd->in.dst_buf) {
		if (copy_to_user((void __user *)user_generic_cmd->in.dst_buf,
				 buf_first_4K_va,
				 (rem == 0) ? output_byte_count : SZ_4K)) {
			user_generic_cmd->out.u.generic.ioctl_extended_status =
				TSRA_CP_GENERIC_IOCTL_INVALID_OUTPUT_BUFFER;

			// Make Sure That the byte count is cleared
			user_generic_cmd->out.u.generic.byte_count = 0;

			TSRA_DEV_LOG_ERROR(
				hsm->cdev_dev,
				"[%s:INFO hsm:%p]. Unable to copy to user destination buffer\n",
				__func__, hsm);
			return -EINVAL;
		}

		if (copy_to_user((void __user *)(user_generic_cmd->in.dst_buf +
						 SZ_4K),
				 buf_second_4K_va, rem)) {
			user_generic_cmd->out.u.generic.ioctl_extended_status =
				TSRA_CP_GENERIC_IOCTL_INVALID_OUTPUT_BUFFER;

			// Make Sure That the byte count is cleared
			user_generic_cmd->out.u.generic.byte_count = 0;

			TSRA_DEV_LOG_ERROR(
				hsm->cdev_dev,
				"[%s:INFO hsm:%p]. Unable to copy to user destination buffer\n",
				__func__, hsm);
			return -EINVAL;
		}
	}

	return 0;
}


static void cleanup_dma_io_array(struct tsra_dma_io *dma_io, int buffer_cnt)
{
	unsigned int i;

	for (i = 0; i < buffer_cnt; i++) {
		if (dma_io[i].uva && dma_io[i].hw_sgl_mem_kva) {
			tsra_dma_io_cleanup(&dma_io[i]);
		}
	}
}

static int tsra_ioctl_hsm_process_data_xfer(
	struct tsra_hsm_fd_ctxt *ctxt,
	struct tsra_hsm *hsm,
	struct tsra_ctrl_data_xfer_cmd *user_data_xfer_cmd,
	unsigned long arg,
	struct tsra_tbor_transport *transport
)
{
	int err = -ENOMEM;
	int cpl_sts_out = TSRA_IOQ_CMD_STS_SUCCESS;
	dma_addr_t src_buf_first_4K_pa = 0, src_buf_second_4K_pa = 0;
	dma_addr_t dst_buf_first_4K_pa = 0, dst_buf_second_4K_pa = 0;

	void *src_buf_first_4K_va = NULL;
	void *src_buf_second_4K_va = NULL;

	void *dst_buf_first_4K_va = NULL;
	void *dst_buf_second_4K_va = NULL;

	struct tsra_hsm_data_xfer_metadata *metadata_buf_va = NULL;
	dma_addr_t metadata_buf_pa = 0;

	__u32 user_dst_buf_length;
	__u32 output_byte_count = 0;

	struct tsra_hsm_cmd_generic_cqe cqe;
	union tsra_hsm_generic_cmd_sqe_src_data src_data = { 0 };
	struct tsra_dma_io *dma_io;
	struct {
		void *va;
		dma_addr_t pa;
	} *oob = NULL;
	bool gen2 = hsm->ctrl->layout->hsm_gen2;
	struct tsra_tbor_transport plain_transport = { 0 };
	int dma_io_count = 0;
	unsigned int i;
	u8 sqe_desc_type;
	u32 seg_sz = 0;

	user_data_xfer_cmd->generic_cmd.out.ctxt = user_data_xfer_cmd->generic_cmd.in.ctxt;

	dma_io = kmalloc_array(TSRA_MAX_DATA_XFER_BUFFERS, sizeof(*dma_io), GFP_KERNEL);
	if (!dma_io) {
		user_data_xfer_cmd->generic_cmd.out.u.generic.ioctl_extended_status =
			TSRA_CP_GENERIC_IOCTL_NO_MEMORY;
		err = -ENOMEM;
		goto error;
	}

	user_dst_buf_length = user_data_xfer_cmd->generic_cmd.in.dst_length;
	if (gen2) {
		oob = kcalloc(TSRA_MAX_DATA_XFER_BUFFERS, sizeof(*oob),
			      GFP_KERNEL);
		if (!oob) {
			user_data_xfer_cmd->generic_cmd.out.u.generic.ioctl_extended_status =
				TSRA_CP_GENERIC_IOCTL_NO_MEMORY;
			goto error_free_dma_io;
		}
		if (!transport) {
			plain_transport.op =
				user_data_xfer_cmd->generic_cmd.in.u.session_data
					.session_control_flags.u.opcode ==
					TSRA_OPCODE_FLOW_IN_SESSION ?
					TSRA_HSM_GEN2_OP_TBOR_SECURE :
					TSRA_HSM_GEN2_OP_TBOR;
			transport = &plain_transport;
		}
	}

	//
	// Just make sure that application did not pass in more than the max number of buffers we support.
	// We will not support more than TSRA_MAX_DATA_XFER_BUFFERS [16] buffers in the data transfer command.
	// If application passes in more than that, we will return an error.
	//
	if (user_data_xfer_cmd->dataxfer_buffers.buffer_cnt > TSRA_MAX_DATA_XFER_BUFFERS) {
		TSRA_DEV_LOG_ERROR(
			&hsm->pdev->dev,
			"[%s:ERROR] Data Transfer Buffer Count Exceeds Max Buffers. buffer_cnt:%d max_buffers:%d",
			__func__, user_data_xfer_cmd->dataxfer_buffers.buffer_cnt,
			TSRA_MAX_DATA_XFER_BUFFERS);

		user_data_xfer_cmd->generic_cmd.out.u.generic.ioctl_extended_status =
			TSRA_CP_GENERIC_IOCTL_INVALID_INPUT_BUFFER;

		err = -EINVAL;
		goto error_free_dma_io;
	}

	/* Data transfer supports both in-session and no-session flows. */
	err = tsra_hsm_validate_session_in_ioctl_cmd(
							ctxt,
							&user_data_xfer_cmd->generic_cmd,
							&src_data);

	if (err) {
		TSRA_DEV_LOG_ERROR(
			&hsm->pdev->dev,
			"[%s:ERROR] Session IOCTL Validation Failed Err:%d",
			__func__, err);

		goto error_free_dma_io;
	}

	/*
	 * Map the user src and destination buffers to the device
	 * Copy the data from the user source buffer to the device
	 * source buffer before we issue the command to the device
	 */
	err = tsra_ioctl_hsm_copy_user_buffers_to_dma_pool(
		hsm, /* file handle context */
		&user_data_xfer_cmd->generic_cmd, /* User ioctl buffer */
		&src_buf_first_4K_va, &src_buf_first_4K_pa,
		&src_buf_second_4K_va, &src_buf_second_4K_pa,
		&dst_buf_first_4K_va, &dst_buf_first_4K_pa,
		&dst_buf_second_4K_va, &dst_buf_second_4K_pa);

	if (err) {
		/*
		 * Function would have filled up the extended status
		 */

		TSRA_DEV_LOG_ERROR(
			&hsm->pdev->dev,
			"[%s:ERROR] Copy User Buffers For Dma Pool Failure Err: %d",
			__func__, err);

		goto error_free_dma_io;
	}

	// Create the Metadata page.
	metadata_buf_va =  dma_pool_alloc(hsm->page_pool, GFP_KERNEL, &metadata_buf_pa);
	if (!metadata_buf_va) {
		err = -ENOMEM;
		TSRA_DEV_LOG_ERROR(
			&hsm->pdev->dev,
			"[%s:ERROR] Failed to allocate metadata buffer",
			__func__);

		user_data_xfer_cmd->generic_cmd.out.u.generic.ioctl_extended_status =
			TSRA_CP_GENERIC_IOCTL_NO_MEMORY;

		tsra_ioctl_hsm_free_dma_buffer_pools(
			hsm, src_buf_first_4K_va, src_buf_first_4K_pa,
			src_buf_second_4K_va, src_buf_second_4K_pa,
			dst_buf_first_4K_va, dst_buf_first_4K_pa,
			dst_buf_second_4K_va, dst_buf_second_4K_pa);

		goto error_free_dma_io;
	}

	memset(metadata_buf_va, 0, sizeof(struct tsra_hsm_data_xfer_metadata));

	// Create the SGL for each of the buffers in the data transfer command. The SGL will be passed to the device in the SQE.
	for (i = 0; i < user_data_xfer_cmd->dataxfer_buffers.buffer_cnt; i++) {

		err = tsra_dma_io_init(
					hsm->pdev,
					user_data_xfer_cmd->dataxfer_buffers.buffers[i].buf_addr,
				   	user_data_xfer_cmd->dataxfer_buffers.buffers[i].xfer_length,
					(user_data_xfer_cmd->dataxfer_buffers.buffers[i].flags &
					 TSRA_DATA_XFER_BUF_DEV_WRITE) ?
						DMA_FROM_DEVICE : DMA_TO_DEVICE,
				   &dma_io[i]);

		if (err) {

			TSRA_DEV_LOG_ERROR(
				&hsm->pdev->dev,
				"[%s:ERROR] DMA IO Init Failed for buffer %d Err: %d",
				__func__, i, err);

			/*
			 * The cleanup function takes the number of buffers to cleanup.
			 * Since the current buffer failed, we will cleanup all the buffers
			 * that were successfully created before this.
			*/
			user_data_xfer_cmd->generic_cmd.out.u.generic.ioctl_extended_status =
					TSRA_CP_GENERIC_IOCTL_INPUT_BUFFER_ACCESS_ERROR;
			dma_io_count = i;
			goto dma_io_cleanup;
		}

		if (gen2) {
			struct tsra_hsm_gen2_oob_desc *descs =
				(void *)metadata_buf_va;
			u32 len = dma_io[i].ubuff_sz;

			dma_io_count = i + 1;
			/*
			 * Only the coherent block is exposed to Duo. Return the
			 * user SG to CPU ownership, retaining directional page pins
			 * (including FOLL_WRITE for outputs) until completion.
			 */
			dma_unmap_sg(&hsm->pdev->dev, dma_io[i].sg,
				     dma_io[i].page_cnt, dma_io[i].dir);
			dma_io[i].sg_cnt = 0;
			oob[i].va = dma_alloc_coherent(&hsm->pdev->dev, len,
						     &oob[i].pa, GFP_KERNEL);
			if (!oob[i].va) {
				err = -ENOMEM;
				user_data_xfer_cmd->generic_cmd.out.u.generic.ioctl_extended_status =
					TSRA_CP_GENERIC_IOCTL_NO_MEMORY;
				goto dma_io_cleanup;
			}
			memset(oob[i].va, 0, len);
			/*
			 * The canonical Duo descriptor names one contiguous data
			 * block. Keep the directional user pages pinned, but
			 * never expose the legacy SGL segment page as that block.
			 */
			if (dma_io[i].dir == DMA_TO_DEVICE) {
				if (sg_pcopy_to_buffer(dma_io[i].sg, dma_io[i].page_cnt,
						      oob[i].va, len, 0) != len)
					err = -EFAULT;
				if (err)
					goto dma_io_cleanup;
			}
			descs[i].addr = cpu_to_le64(oob[i].pa);
			descs[i].len = cpu_to_le32(len);
			/*
			 * Forward the item's already-known direction (see the
			 * DMA_FROM_DEVICE/DMA_TO_DEVICE choice above) into the
			 * descriptor's reserved byte for a vsock-backed device
			 * (tsra2sock) that cannot otherwise recover it from this
			 * SGL-shaped descriptor alone. Real Duo/Gen2 hardware
			 * firmware ignores this bit (see its definition's
			 * comment).
			 */
			if (dma_io[i].dir == DMA_FROM_DEVICE)
				descs[i].reserved[0] |=
					TSRA_HSM_GEN2_OOB_DESC_DEV_WRITE;
			continue;
		}

		err = tsra_dma_io_xlat(&dma_io[i]);
		if (err) {
			TSRA_DEV_LOG_ERROR(
				&hsm->pdev->dev,
				"[%s:ERROR] DMA IO Translate Failed for buffer %d Err: %d",
				__func__, i, err);

			/*
			 * The cleanup function takes the number of buffers to cleanup.
			 * Since the XLAT failed, the buffer was still created.
			 * So our call to cleanup will include this buffer as well.
			*/
			user_data_xfer_cmd->generic_cmd.out.u.generic.ioctl_extended_status =
					TSRA_CP_GENERIC_IOCTL_INPUT_BUFFER_ACCESS_ERROR;

			dma_io_count = i + 1;
			goto dma_io_cleanup;
		}

		/*
		 * For the data transfer command the MAX data transfer supported in 32 KB.
		 * This always fits in a single SGL segment. If the segment count is greater than 1,
		 * there is something wrong with the SGL creation logic.
		 *
		 */

		if (dma_io[i].hw_seg_cnt > 1) {

			TSRA_DEV_LOG_ERROR(
				&hsm->pdev->dev,
				"[%s:ERROR] DMA SGL Segment Count Exceeds 1 for buffer %d Err: %d",
				__func__, i, err);


			/*
			 * The cleanup function takes the number of buffers to cleanup.
			 * Since the XLAT failed, the buffer was still created.
			 * So our call to cleanup will include this buffer as well.
			*/

			user_data_xfer_cmd->generic_cmd.out.u.generic.ioctl_extended_status =
					TSRA_CP_GENERIC_IOCTL_INPUT_BUFFER_ACCESS_ERROR;

			err = -EINVAL;
			dma_io_count = i + 1;
			goto dma_io_cleanup;
		}

		// Update the metadata buffer with the first SGL descriptor for this buffer.
		// If there is only one segment, this means that all the sgl entries
		// fit on the first page itself. We calculate the size accordingly.
		sqe_desc_type = TSRA_SGL_DESCR_TYPE_SEGMENT;
		seg_sz = PAGE_SIZE;

		if (dma_io[i].hw_seg_cnt == 1) {
			sqe_desc_type = TSRA_SGL_DESCR_TYPE_LAST_SEGMENT;
			seg_sz = sizeof(struct tsra_dma_io_sgl_desc) *
				 dma_io[i].sg_cnt;
		}

		metadata_buf_va->sgl_desc_first[i].addr =
			dma_io[i].hw_sgl_mem_paddr;
		metadata_buf_va->sgl_desc_first[i].desc_type = sqe_desc_type;
		metadata_buf_va->sgl_desc_first[i].desc_sub_type =
			TSRA_SGL_DESCR_SUBTYPE_ADDRESS;
		metadata_buf_va->sgl_desc_first[i].len = seg_sz;
	}

	src_data.metadata_with_session.metadata_page_addr = metadata_buf_pa;
	src_data.metadata_with_session.metadata_size =
		user_data_xfer_cmd->dataxfer_buffers.buffer_cnt *
		sizeof(struct tsra_dma_io_sgl_desc);

	err = tsra_hsm_passthrough_cmd(
				hsm,
				user_data_xfer_cmd->generic_cmd.in.opc,
				user_data_xfer_cmd->generic_cmd.in.cmdset,
				0,
				src_buf_first_4K_pa,
				src_buf_second_4K_pa,
				user_data_xfer_cmd->generic_cmd.in.src_length,
				dst_buf_first_4K_pa,
				dst_buf_second_4K_pa,
				user_dst_buf_length,
				&src_data,
				&cqe,
				&cpl_sts_out, transport);

	if (err < 0) {
		// EAGAIN is returned when abort is in progress or the command is
		// aborted.

		if (err == -EAGAIN) {
			tsra_hsm_fill_error_sts(hsm, &user_data_xfer_cmd->generic_cmd,
						  cpl_sts_out);
		}

		TSRA_DEV_LOG_ERROR(
			&hsm->pdev->dev,
			"[%s:ERROR] Tsra Pass Through Cmd Failed Err: %d extended_sts:0x%x",
			__func__, err,
			user_data_xfer_cmd->generic_cmd.out.u.generic.ioctl_extended_status);

		dma_io_count = user_data_xfer_cmd->dataxfer_buffers.buffer_cnt;
		goto dma_io_cleanup;
	}

	/*
	 * copy status from cqe and bytes returned back into user output buffer
	 */

	user_data_xfer_cmd->generic_cmd.out.status = cqe.psf.fld.sc;

	output_byte_count = user_data_xfer_cmd->generic_cmd.out.u.generic.byte_count =
		(u32)cqe.cqe_data.session_data.byte_count;

	if (gen2 && (output_byte_count > user_dst_buf_length || transport->error)) {
		err = -EIO;
		dma_io_count = user_data_xfer_cmd->dataxfer_buffers.buffer_cnt;
		goto dma_io_cleanup;
	}

	if (output_byte_count > user_dst_buf_length) {

		TSRA_DEV_LOG_ERROR(
			&hsm->pdev->dev,
			"[%s:ERROR] Device has returned length=%d greater than expected size=%d\n",
			__func__, output_byte_count,
			user_dst_buf_length);

		output_byte_count = user_dst_buf_length;
	}

	user_data_xfer_cmd->generic_cmd.out.u.generic.byte_count = output_byte_count;

	// Copy the Destination Data Back To The User
	err = tsra_ioctl_hsm_copy_device_data_to_user_buffers(
		ctxt->hsm,
		&user_data_xfer_cmd->generic_cmd,
		dst_buf_first_4K_va,
		dst_buf_second_4K_va,
		output_byte_count);

	if (err) {
		// Just log the error to make sure but
		// Continue to copy the ioctl data structure
		// back to the user.
		TSRA_DEV_LOG_ERROR(
			&hsm->pdev->dev,
			"[%s:ERROR] Failed To Copy Device Data To User Buffer [Fst:%p, Snd:%p]  [CpySz:0x%x]\n",
			__func__, dst_buf_first_4K_va,
			dst_buf_second_4K_va, output_byte_count);
	}

	dma_io_count = user_data_xfer_cmd->dataxfer_buffers.buffer_cnt;
	if (gen2 && !err && !cqe.psf.fld.sc) {
		for (i = 0; i < dma_io_count; i++) {
			u32 len = dma_io[i].ubuff_sz;

			if (dma_io[i].dir != DMA_FROM_DEVICE)
				continue;
			if (sg_pcopy_from_buffer(dma_io[i].sg, dma_io[i].page_cnt,
						oob[i].va, len, 0) != len)
				err = -EFAULT;
		}
	}

dma_io_cleanup:
	if (oob) {
		for (i = 0; i < dma_io_count; i++) {
			if (oob[i].va) {
				memzero_explicit(oob[i].va, dma_io[i].ubuff_sz);
				dma_free_coherent(&hsm->pdev->dev, dma_io[i].ubuff_sz,
						  oob[i].va, oob[i].pa);
			}
		}
	}
	cleanup_dma_io_array(dma_io, dma_io_count);
	if (metadata_buf_va)
		dma_pool_free(hsm->page_pool, metadata_buf_va, metadata_buf_pa);

	tsra_ioctl_hsm_free_dma_buffer_pools(
		hsm, src_buf_first_4K_va, src_buf_first_4K_pa,
		src_buf_second_4K_va, src_buf_second_4K_pa,
		dst_buf_first_4K_va, dst_buf_first_4K_pa,
		dst_buf_second_4K_va, dst_buf_second_4K_pa);

error_free_dma_io:
	kfree(oob);
	kfree(dma_io);

error:
	if (copy_to_user((void __user *)arg, user_data_xfer_cmd,
			 sizeof(struct tsra_ctrl_data_xfer_cmd))) {

		err = -EFAULT;

		TSRA_DEV_LOG_ERROR(
			hsm->cdev_dev,
			"[%s:ERROR] Error copying ioctl buffer back to user",
			__func__);
	}

	return err;
}

/**
 * tsra_ioctl_hsm_process_generic_ioctl_session
 * Main handler for the ioctl using the session handling
 * semantics.
 *
 * Note device may still be only having FW that does not
 * validate sessions. We have to be able to handle
 * both types of devices correctly.
 */
static int tsra_ioctl_hsm_process_generic_ioctl_session(
	struct tsra_hsm_fd_ctxt *ctxt, struct tsra_hsm *hsm,
	struct tsra_cp_generic_cmd *user_generic_cmd, unsigned long arg,
	struct tsra_tbor_transport *transport)
{
	int err = -ENOMEM;
	int cpl_sts_out = TSRA_IOQ_CMD_STS_SUCCESS;
	dma_addr_t src_buf_first_4K_pa = 0, src_buf_second_4K_pa = 0;
	dma_addr_t dst_buf_first_4K_pa = 0, dst_buf_second_4K_pa = 0;

	void *src_buf_first_4K_va = NULL;
	void *src_buf_second_4K_va = NULL;

	void *dst_buf_first_4K_va = NULL;
	void *dst_buf_second_4K_va = NULL;

	__u32 user_dst_buf_length;
	__u32 output_byte_count = 0;

	struct tsra_hsm_cmd_generic_cqe cqe;
	union tsra_hsm_generic_cmd_sqe_src_data src_data = { 0 };

	user_generic_cmd->out.ctxt = user_generic_cmd->in.ctxt;

	user_dst_buf_length = user_generic_cmd->in.dst_length;

	err = tsra_hsm_validate_session_in_ioctl_cmd(ctxt, user_generic_cmd,
						     &src_data);
	if (err) {
		TSRA_DEV_LOG_ERROR(
			&hsm->pdev->dev,
			"[%s:ERROR] Session IOCTL Validation Failed Err:%d",
			__func__, err);

		goto error;
	}

	/*
	 * Map the user src and destination buffers to the device
	 * Copy the data from the user source buffer to the device
	 * source buffer before we issue the command to the device
	 */
	err = tsra_ioctl_hsm_copy_user_buffers_to_dma_pool(
		hsm, /* file handle context */
		user_generic_cmd, /* User ioctl buffer */
		&src_buf_first_4K_va, &src_buf_first_4K_pa,
		&src_buf_second_4K_va, &src_buf_second_4K_pa,
		&dst_buf_first_4K_va, &dst_buf_first_4K_pa,
		&dst_buf_second_4K_va, &dst_buf_second_4K_pa);

	if (err) {
		/*
		 * Function would have filled up the extended status
		 */

		TSRA_DEV_LOG_ERROR(
			&hsm->pdev->dev,
			"[%s:ERROR] Copy User Buffers For Dma Pool Failure Err: %d",
			__func__, err);

		goto error;
	}

	err = tsra_hsm_passthrough_cmd(
		hsm, user_generic_cmd->in.opc, user_generic_cmd->in.cmdset, 0,
		src_buf_first_4K_pa, src_buf_second_4K_pa,
		user_generic_cmd->in.src_length, dst_buf_first_4K_pa,
		dst_buf_second_4K_pa, user_dst_buf_length, &src_data, &cqe,
		&cpl_sts_out, transport);

	if (err < 0) {
		// EAGAIN is returned when abort is in progress or the command is
		// aborted.
		if (err == -EAGAIN) {
			tsra_hsm_fill_error_sts(hsm, user_generic_cmd,
						cpl_sts_out);
		}

		TSRA_DEV_LOG_ERROR(
			&hsm->pdev->dev,
			"[%s:ERROR] Tsra Pass Through Cmd Failed Err: %d extended_sts:0x%x",
			__func__, err,
			user_generic_cmd->out.u.generic.ioctl_extended_status);

		goto dma_pool_alloc_fail;
	}

	/* copy status from cqe and bytes returned back into user output buffer
	 */

	user_generic_cmd->out.status = cqe.psf.fld.sc;
	user_generic_cmd->out.u.generic.byte_count =
		(u32)cqe.cqe_data.session_data.byte_count;

	if (user_generic_cmd->in.cmdset == CP_CMD_SESSION_GENERIC) {
		/*
		 * Do session handling from the cqe data
		 * (opcodes in command for open session, close session and in session
		 *  need handling)
		 */
		(void)tsra_hsm_process_session_in_cmd_completion(
			ctxt, &src_data, &cqe);

		output_byte_count = user_generic_cmd->out.u.generic.byte_count;
		if (transport && output_byte_count > user_dst_buf_length) {
			err = -EOVERFLOW;
			goto dma_pool_alloc_fail;
		}

		/*
		 * The following condition if true means that the device
		 * has returned a byte count bigger than our output buffer
		 * The device has DMAd into kernel buffers (DMA pool)
		 * If this happens, normalize the # of bytes to copy and
		 * log an error
		 */
		if (output_byte_count > user_dst_buf_length) {
			TSRA_DEV_LOG_ERROR(
				&hsm->pdev->dev,
				"[%s:ERROR] Device has returned length=%d greater than expected size=%d\n",
				__func__, output_byte_count,
				user_dst_buf_length);

			output_byte_count = user_dst_buf_length;
		}

		user_generic_cmd->out.u.generic.byte_count = output_byte_count;

		// Copy the Destination Data Back To The User
		err = tsra_ioctl_hsm_copy_device_data_to_user_buffers(
			ctxt->hsm, user_generic_cmd, dst_buf_first_4K_va,
			dst_buf_second_4K_va, output_byte_count);

		if (err) {
			// Just log the error to make sure but
			// Continue to copy the ioctl data structure
			// back to the user.
			TSRA_DEV_LOG_ERROR(
				&hsm->pdev->dev,
				"[%s:ERROR] Failed To Copy Device Data To User Buffer [Fst:%p, Snd:%p]  [CpySz:0x%x]\n",
				__func__, dst_buf_first_4K_va,
				dst_buf_second_4K_va, output_byte_count);
		}
	}

dma_pool_alloc_fail:
	tsra_ioctl_hsm_free_dma_buffer_pools(
		hsm, src_buf_first_4K_va, src_buf_first_4K_pa,
		src_buf_second_4K_va, src_buf_second_4K_pa, dst_buf_first_4K_va,
		dst_buf_first_4K_pa, dst_buf_second_4K_va,
		dst_buf_second_4K_pa);

error:
	if (copy_to_user((void __user *)arg, user_generic_cmd,
			 sizeof(struct tsra_cp_generic_cmd))) {
		err = -EFAULT;
		TSRA_DEV_LOG_ERROR(
			hsm->cdev_dev,
			"[%s:ERROR] Error copying ioctl buffer back to user",
			__func__);
	}

	return err;
}


/*
 * tsra_ioctl_hsm_get_device_info
 * Method to implement GET_DEVICE_INFO ioctl on the HSM interface.
 * This ioctl is the same as the GET_DEVICE_INFO on the management interface
 *  The management interface is only lighted up for PF.
 * This interface is available for
 */
static int tsra_ioctl_hsm_get_device_info(struct tsra_hsm *hsm,
					  unsigned long arg)
{
	int err = 0;
	struct tsra_ctrl_dev_info info;
	size_t min_size =
		offsetofend(struct tsra_ctrl_dev_info, device_entropy);

	TSRA_DEV_LOG_ENTRY(hsm->cdev_dev, "%s hsm:%p", __func__, hsm);
	if (copy_from_user(&info, (void __user *)arg, min_size)) {
		err = -EFAULT;
		TSRA_DEV_LOG_ERROR(
			hsm->cdev_dev,
			"[hsm-get-dev-info] copy from user failed\n");
		goto err;
	}

	if (info.argsz < sizeof(info)) {
		err = -EINVAL;
		TSRA_DEV_LOG_ERROR(
			hsm->cdev_dev,
				   "[hsm-get-dev-info] invalid argument size");
		goto err;
	}

	err = tsra_ctrl_dev_get_dev_info(hsm->ctrl, &info);
	if (copy_to_user((void __user *)arg, &info, min_size)) {
		err = -EFAULT;
		TSRA_DEV_LOG_ERROR(hsm->cdev_dev,
				   "[hsm-get-dev-info] copy to user failed");
	}

err:
	TSRA_DEV_LOG_EXIT(hsm->cdev_dev, "%s hsm:%p", __func__, hsm);
	return err;
}

static int tsra_hsm_dev_open(struct inode *inode, struct file *file)
{
	struct tsra_hsm_fd_ctxt *ctxt;
	int i;
	struct tsra_hsm *hsm =
		container_of(inode->i_cdev, struct tsra_hsm, cdev);

	ctxt = vmalloc(sizeof(struct tsra_hsm_fd_ctxt));

	if (!ctxt)
		return -ENOMEM;

	memset(ctxt, 0, sizeof(*ctxt));

	for (i = 0; i < TSRA_MAX_SESSIONS_PER_FD; i++) {
		ctxt->sessions[i].id = (u16)-1;
		ctxt->sessions[i].valid = false;
		ctxt->sessions[i].short_app_id_is_valid = false;
		ctxt->sessions[i].short_app_id = (u8)-1;
	}

	// Initialize the context
	ctxt->hsm = hsm;
	ctxt->owning_task = task_tgid_nr(current);
	mutex_init(&ctxt->lock);

	// Save the context as private data so we can retrieve it later
	file->private_data = ctxt;
	return 0;
}

/*
 * Function :- tsra_ioctl_hsm_validate_argument
 *  Validates that the argument to the HSM ioctl meets minimum
 *  requirements.
 *
 *  The buffer must have an ioctl header at offset 0.
 *  Length in the header must be at least equal to the expected length
 *  If source buffer length is greater than zero, source buffer must be non-NULL
 *  If destination buffer length is greater than zero, destination buffer must be NON-nULL
 *  Length of source and destination buffers must be less or equal to 8K.
 *
 * Returns 0 on success
 * Other values on failures.
 */
static int tsra_ioctl_hsm_validate_generic(
	struct tsra_hsm_fd_ctxt *ctxt,
	struct tsra_cp_generic_cmd *user_generic_cmd,
	enum CP_CMD_SET expected_cmdset)
{
	if (TSRA_CTRL_IS_ABORT_IN_PROGRESS(ctxt->hsm->ctrl)) {
		TSRA_DEV_LOG_ERROR(
			ctxt->hsm->cdev_dev,
			"HSM ioctl: An abort is currently in progress.\n");

		user_generic_cmd->out.u.generic.ioctl_extended_status =
			GENERATE_STATUS_CODE(TSRA_STS_SRC_ABORT,
					     TSRA_ABORT_IN_PROGRESS);

		return -EAGAIN;
	}

	if (!TSRA_CTRL_ST_ISRDY(ctxt->hsm->ctrl)) {
		TSRA_DEV_LOG_ERROR(
			&ctxt->hsm->pdev->dev,
			"HSM ioctl: Device is not ready. Unable to execute command on the device [Rdy_Sts:%d AbortSts:%d]\n",
			TSRA_CTRL_GET_STATE(ctxt->hsm->ctrl),
			TSRA_CTRL_GET_ABORT_STATE(ctxt->hsm->ctrl));

		user_generic_cmd->out.u.generic.ioctl_extended_status =
			TSRA_CP_GENERIC_IOCTL_DEVICE_ERROR;

		return -EAGAIN;
	}
	/*
	 * On the HSM channel, at present only commands with cmdset == Generic
	 * are supported. Fail everything else.
	 */

	if (user_generic_cmd->in.cmdset != expected_cmdset) {

		TSRA_DEV_LOG_ERROR(
			ctxt->hsm->cdev_dev,
			"[%s:ERROR] Ioctl buffer validation failed. Cmdset[%d] is not supported for expected cmdset[%d]\n",
			__func__, user_generic_cmd->in.cmdset, expected_cmdset);
		user_generic_cmd->out.u.generic.ioctl_extended_status =
			TSRA_CP_GENERIC_IOCTL_INVALID_CMDSET;
		return -EINVAL;
	}

	if ((user_generic_cmd->in.src_length > (SZ_4K * 2))) {
		TSRA_DEV_LOG_ERROR(
			ctxt->hsm->cdev_dev,
			"[%s:ERROR]. Length of input buffer=%d greater than 8k\n",
			__func__, user_generic_cmd->in.src_length);
		user_generic_cmd->out.u.generic.ioctl_extended_status =
			TSRA_CP_GENERIC_IOCTL_INPUT_BUFFER_ABOVE_8K;
		return -EINVAL;
	}

	if ((user_generic_cmd->in.dst_length > (SZ_4K * 2))) {
		TSRA_DEV_LOG_ERROR(
			ctxt->hsm->cdev_dev,
			"[%s:ERROR]. Length of output buffer=%d greater than 8k\n",
			__func__, user_generic_cmd->in.dst_length);
		user_generic_cmd->out.u.generic.ioctl_extended_status =
			TSRA_CP_GENERIC_IOCTL_OUTPUT_BUFFER_ABOVE_8K;
		return -EINVAL;
	}

	/*
	 * If the length of the input buffer is zero but the user has
	 * provided a source buffer pointer, ioctl fails. Same for output buffer.
	 * It is ok for length and buffer to be NULL.
	 */
	if (!user_generic_cmd->in.src_length && user_generic_cmd->in.src_buf) {
		TSRA_DEV_LOG_ERROR(
			ctxt->hsm->cdev_dev,
			"[%s:ERROR] Input buffer is Not Null [%p] but length is zero [%d]\n",
			__func__, user_generic_cmd->in.src_buf,
			user_generic_cmd->in.src_length);

		user_generic_cmd->out.u.generic.ioctl_extended_status =
			TSRA_CP_GENERIC_IOCTL_INVALID_INPUT_BUFFER;
		return -EINVAL;
	}

	/*
	 * If the length of the input buffer is valid but the user has not
	 * provided a source buffer, ioctl fails. Same for output buffer.
	 * It is ok for length and buffer to be NULL.
	 */
	if (user_generic_cmd->in.src_length && !user_generic_cmd->in.src_buf) {
		TSRA_DEV_LOG_ERROR(
			ctxt->hsm->cdev_dev,
			"[%s:ERROR] Input buffer is non-zero length[%d] but input buffer is NULL\n",
			__func__, user_generic_cmd->in.src_length);
		user_generic_cmd->out.u.generic.ioctl_extended_status =
			TSRA_CP_GENERIC_IOCTL_INVALID_INPUT_BUFFER;
		return -EINVAL;
	}

	if (!user_generic_cmd->in.dst_length && user_generic_cmd->in.dst_buf) {
		TSRA_DEV_LOG_ERROR(
			ctxt->hsm->cdev_dev,
			"[%s:ERROR] Output buffer is Not Null [%p] but length is zero [%d]\n",
			__func__, user_generic_cmd->in.dst_buf,
			user_generic_cmd->in.dst_length);

		user_generic_cmd->out.u.generic.ioctl_extended_status =
			TSRA_CP_GENERIC_IOCTL_INVALID_OUTPUT_BUFFER;
		return -EINVAL;
	}

	if (user_generic_cmd->in.dst_length && !user_generic_cmd->in.dst_buf) {
		TSRA_DEV_LOG_ERROR(
			ctxt->hsm->cdev_dev,
			"[%s:ERROR] Output buffer is non-zero length[%d] but output buffer is NULL\n",
			__func__, user_generic_cmd->in.dst_length);
		user_generic_cmd->out.u.generic.ioctl_extended_status =
			TSRA_CP_GENERIC_IOCTL_INVALID_OUTPUT_BUFFER;
		return -EINVAL;
	}

	return 0;
}

static int tsra_ioctl_reset_device(struct tsra_ctrl *ctrl,
				     unsigned long arg)
{
	int err = 0;
	struct device *dev = &ctrl->pdev->dev;
	struct reset_device_data info;

	TSRA_DEV_LOG_ENTRY(dev, "%s", __func__);

	if (!capable(CAP_SYS_ADMIN)) {
		TSRA_DEV_LOG_ERROR(dev, "[%s] caller lacks CAP_SYS_ADMIN\n",
				   __func__);
		return -EPERM;
	}

	if (copy_from_user(&info, (void __user *)arg, sizeof(info))) {
		err = -EFAULT;
		TSRA_DEV_LOG_ERROR(dev, "[%s:%d] copy from user failed\n",
				   __FUNCTION__, __LINE__);

		goto err;
	}

	if (info.hdr.szioctldata < sizeof(info)) {
		err = -EINVAL;
		TSRA_DEV_LOG_ERROR(dev, "[%s] invalid argument size [%d]",
				   __FUNCTION__, info.hdr.szioctldata);

		goto err;
	}

	if (!TSRA_CTRL_ST_ISRDY(ctrl)) {
		err = -EINVAL;
		info.rst_out_data.abort_sts = ABORT_STATUS_INVALID_DEVICE_STATE;

		TSRA_DEV_LOG_ERROR(dev, "[%s] Invalid Device State [%d]",
				   __FUNCTION__, TSRA_CTRL_GET_STATE(ctrl));

		if (copy_to_user((void __user *)arg, &info, sizeof(info))) {
			err = -EFAULT;
			TSRA_DEV_LOG_ERROR(dev, "[%s:%d] copy to user failed",
					   __FUNCTION__, __LINE__);
		}

		return err;
	}

	if ((info.rst_in_data.abort_type <= ABORT_TYPE_RESERVED) ||
	    (info.rst_in_data.abort_type >= ABORT_TYPE_MAX)) {
		err = -EINVAL;
		info.rst_out_data.abort_sts = ABORT_STATUS_INVALID_TYPE;

		TSRA_DEV_LOG_ERROR(dev, "[%s] Invalid Abort Type [%d]",
				   __FUNCTION__, info.rst_in_data.abort_type);

		if (copy_to_user((void __user *)arg, &info, sizeof(info))) {
			err = -EFAULT;
			TSRA_DEV_LOG_ERROR(dev, "[%s:%d] copy to user failed",
					   __FUNCTION__, __LINE__);
		}

		return err;
	}

	if (TSRA_CTRL_IS_ABORT_IN_PROGRESS(ctrl)) {
		err = -EINVAL;
		info.rst_out_data.abort_sts = ABORT_STATUS_ALREADY_IN_PROGRESS;

		TSRA_DEV_LOG_ERROR(dev, "[%s] Abort Already In Progress [%d]",
				   __FUNCTION__, info.rst_in_data.abort_type);

		if (copy_to_user((void __user *)arg, &info, sizeof(info))) {
			err = -EFAULT;
			TSRA_DEV_LOG_ERROR(dev, "[%s:%d] copy to user failed",
					   __FUNCTION__, __LINE__);
		}
		return err;
	}

	info.rst_out_data.abort_sts = ABORT_STATUS_SUCCESS;
	err = tsra_abort(ctrl, NULL, NULL, false,
			   info.rst_in_data.abort_type, false);
	if (err) {
		TSRA_DEV_LOG_ERROR(
			dev, "[%s] User Requested Abort Failed [err:%d]",
				   __FUNCTION__, err);
		info.rst_out_data.abort_sts = ABORT_STATUS_FAILED;
	}

	if (copy_to_user((void __user *)arg, &info, sizeof(info))) {
		err = -EFAULT;
		TSRA_DEV_LOG_ERROR(dev, "[%s:%d] copy to user failed",
				   __FUNCTION__, __LINE__);
	}

err:
	TSRA_DEV_LOG_EXIT(dev, "%s", __func__);
	return err;
}


static int tsra_ioctl_hsm_validate_argument(
	struct tsra_hsm_fd_ctxt *ctxt, unsigned long arg,
	struct tsra_cp_generic_cmd *user_generic_cmd,
	enum CP_CMD_SET expected_cmdset)
{
	if (copy_from_user(user_generic_cmd, (void __user *)arg,
			   sizeof(*user_generic_cmd))) {
		TSRA_DEV_LOG_ERROR(ctxt->hsm->cdev_dev,
				     "[%s:ERROR] copy_from_user failed\n", __func__);
		return -EINVAL;
	}
	if (user_generic_cmd->hdr.szioctldata < sizeof(*user_generic_cmd)) {
		TSRA_DEV_LOG_ERROR(ctxt->hsm->cdev_dev,
				     "[%s:ERROR] Invalid IOCTL size %u\n", __func__,
				     user_generic_cmd->hdr.szioctldata);
		return -EINVAL;
	}
	return tsra_ioctl_hsm_validate_generic(ctxt, user_generic_cmd,
						expected_cmdset);
}

static int tsra_ioctl_hsm_validate_data_xfer_buffers(
	struct tsra_hsm_fd_ctxt *ctxt,
	struct tsra_ctrl_data_xfer_cmd *user_data_xfer_cmd)
{
	u8 session_ctrl_opcode;
	int err = 0;
	int i;

	// validate the buffer count
	if ( (!user_data_xfer_cmd->dataxfer_buffers.buffer_cnt) || 
		 (user_data_xfer_cmd->dataxfer_buffers.buffer_cnt > TSRA_MAX_DATA_XFER_BUFFERS) ||
		 (user_data_xfer_cmd->dataxfer_buffers.buffer_cnt > TSRA_MAX_DATA_XFER_DEVICE_BUFFERS)) {

		TSRA_DEV_LOG_ERROR(
			ctxt->hsm->cdev_dev,
			"[%s:ERROR] Data transfer buffer count [%d] exceeds the maximum allowed [App:%d  | Device:%d]\n",
			__func__, user_data_xfer_cmd->dataxfer_buffers.buffer_cnt,
			TSRA_MAX_DATA_XFER_BUFFERS,
			TSRA_MAX_DATA_XFER_DEVICE_BUFFERS);

		user_data_xfer_cmd->generic_cmd.out.u.generic.ioctl_extended_status =
			TSRA_CP_GENERIC_IOCTL_INVALID_INPUT_BUFFER;

		return -EINVAL;
	}

	/* Validate the final generic snapshot before using any of its fields. */
	err = tsra_ioctl_hsm_validate_generic(ctxt,
						  &user_data_xfer_cmd->generic_cmd,
						  CP_CMD_SET_DATA_XFER);
	if (err)
		return err;

	if (ctxt->hsm->ctrl->layout->hsm_gen2 &&
	    (user_data_xfer_cmd->generic_cmd.in.opc != 2 ||
	     !user_data_xfer_cmd->generic_cmd.in.src_length ||
	     !user_data_xfer_cmd->generic_cmd.in.dst_length))
		return -EINVAL;

	session_ctrl_opcode = user_data_xfer_cmd->generic_cmd.in.u.session_data
				      .session_control_flags.u.opcode;
	if ((session_ctrl_opcode != TSRA_OPCODE_FLOW_NO_SESSION) &&
	    (session_ctrl_opcode != TSRA_OPCODE_FLOW_IN_SESSION)) {
		TSRA_DEV_LOG_ERROR(
			ctxt->hsm->cdev_dev,
			"[%s:ERROR] Invalid session flow opcode[%u] for DATA_XFER\n",
			__func__, session_ctrl_opcode);
		user_data_xfer_cmd->generic_cmd.out.u.generic
			.ioctl_extended_status =
			TSRA_CP_GENERIC_IOCTL_INVALID_SESSION_OPCODE;
		return -EINVAL;
	}

	// Validate each of the data transfer buffers. 
	for (i = 0; i < user_data_xfer_cmd->dataxfer_buffers.buffer_cnt; i++) {

		if (user_data_xfer_cmd->dataxfer_buffers.buffers[i].xfer_length > TSRA_MAX_DATA_XFER_PER_BUFFER) {
			TSRA_DEV_LOG_ERROR(
				ctxt->hsm->cdev_dev,
				"[%s:ERROR] Data transfer buffer[%d] length [%d] exceeds the maximum allowed [%d]\n",
				__func__, i,
				user_data_xfer_cmd->dataxfer_buffers.buffers[i].xfer_length,
				TSRA_MAX_DATA_XFER_PER_BUFFER);
			user_data_xfer_cmd->generic_cmd.out.u.generic.ioctl_extended_status =
				TSRA_CP_GENERIC_IOCTL_INVALID_INPUT_BUFFER;
			return -EINVAL;
		}

		if (user_data_xfer_cmd->dataxfer_buffers.buffers[i].flags & ~TSRA_DATA_XFER_BUF_FLAGS_MASK) {
			TSRA_DEV_LOG_ERROR(
				ctxt->hsm->cdev_dev,
				"[%s:ERROR] Data transfer buffer[%d] has unknown flags [0x%x]\n",
				__func__, i,
				user_data_xfer_cmd->dataxfer_buffers.buffers[i].flags);
			user_data_xfer_cmd->generic_cmd.out.u.generic.ioctl_extended_status =
				TSRA_CP_GENERIC_IOCTL_INVALID_INPUT_BUFFER;
			return -EINVAL;
		}

		// Both the transfer length and the buffer address must be non-zero. If either is zero, return error.
		if (!user_data_xfer_cmd->dataxfer_buffers.buffers[i].xfer_length || !user_data_xfer_cmd->dataxfer_buffers.buffers[i].buf_addr) {

			TSRA_DEV_LOG_ERROR(
				ctxt->hsm->cdev_dev,
				"[%s:ERROR] Data transfer buffer[%d] length is zero Or buffer address is NULL [%p]\n",
				__func__, i,
				user_data_xfer_cmd->dataxfer_buffers.buffers[i].buf_addr);

			user_data_xfer_cmd->generic_cmd.out.u.generic.ioctl_extended_status =
				TSRA_CP_GENERIC_IOCTL_INVALID_INPUT_BUFFER;

			return -EINVAL;
		}
	}

	return 0;
}


static int tsra_ioctl_hsm_validate_data_xfer(
	struct tsra_hsm_fd_ctxt *ctxt, unsigned long arg,
	struct tsra_ctrl_data_xfer_cmd *user_data_xfer_cmd)
{
	if (copy_from_user(user_data_xfer_cmd, (void __user *)arg,
			   sizeof(*user_data_xfer_cmd))) {
		TSRA_DEV_LOG_ERROR(ctxt->hsm->cdev_dev,
				     "[%s:ERROR] copy_from_user failed\n", __func__);
		return -EINVAL;
	}
	if (user_data_xfer_cmd->generic_cmd.hdr.szioctldata <
	    sizeof(*user_data_xfer_cmd)) {
		TSRA_DEV_LOG_ERROR(ctxt->hsm->cdev_dev,
				     "[%s:ERROR] Invalid DATA_XFER IOCTL size %u\n",
				     __func__, user_data_xfer_cmd->generic_cmd.hdr.szioctldata);
		return -EINVAL;
	}
	return tsra_ioctl_hsm_validate_data_xfer_buffers(ctxt, user_data_xfer_cmd);
}

static long tsra_hsm_dev_ioctl(struct file *file, unsigned int ioctl_value,
			       unsigned long arg)
{
	int err;
	struct tsra_hsm_fd_ctxt *ctxt =
		(struct tsra_hsm_fd_ctxt *)(file->private_data);
	struct tsra_hsm *hsm;
	struct tsra_cp_generic_cmd cmd;
	struct tsra_ctrl_data_xfer_cmd *data_xfer_cmd;

	if (!ctxt) {
		TSRA_LOG_ERROR("%s failed. Ctxt is NULL. file:%p arg:%p\n",
			       __func__, file, (void *)arg);
		return -ENOTTY;
	}

	if (!ctxt->hsm) {
		TSRA_LOG_ERROR("%s HSM is NULL. ctxt: %p file:%p arg:%p\n",
			       __func__, ctxt, file, (void *)arg);
		return -ENOTTY;
	}

	if (ctxt->owning_task != task_tgid_nr(current)) {
		TSRA_DEV_LOG_ERROR(
			&ctxt->hsm->pdev->dev,
			"HSM ioctl: Task issuing ioctl[%d] is not the owner of the file handle[%d]\n",
			task_tgid_nr(current), ctxt->owning_task);

		ctxt->hsm->ctrl->proc_not_own_fd_cnt++;
		return -EACCES;
	}

	hsm = ctxt->hsm;
	memset(&cmd, 0, sizeof(cmd));

	switch (ioctl_value) {
		case TSRA_GET_DEV_INFO_IOCTL: {
			if (TSRA_CTRL_IS_ABORT_IN_PROGRESS(hsm->ctrl)) {
				TSRA_DEV_LOG_ERROR(
					&hsm->pdev->dev,
					"HSM ioctl: An abort is currently in progress on the controller. Retry command\n");

				return -EAGAIN;
			}

			if (!TSRA_CTRL_ST_ISRDY(hsm->ctrl)) {
			TSRA_DEV_LOG_ERROR(
					&ctxt->hsm->pdev->dev,
					"HSM DevInfo ioctl: Device is not ready. Unable to execute command on the device\n");
				return -ENOTTY;
			}

			err = tsra_ioctl_hsm_get_device_info(ctxt->hsm, arg);
			if (err) {
				TSRA_DEV_LOG_ERROR(
					&hsm->pdev->dev,
					"HSM ioctl: HSM_GET_DEVICE_INFO failed. hsm=%p arg=%p\n",
					hsm, (void *)arg);
			}
			break;
		}

		case TSRA_CTRL_PATH_GENERIC_IOCTL_SESSION: {
			err = tsra_ioctl_hsm_validate_argument(ctxt, arg, &cmd,
								     CP_CMD_SESSION_GENERIC);
			if (err) {
				TSRA_DEV_LOG_ERROR(
					&hsm->pdev->dev,
					"HSM ioctl: CTRL_PATH_CMD_NEW_IOCTL_SESSION. validation of input buffer failed. hsm=%p arg=%p\n",
					hsm, (void *)arg);

				if (copy_to_user((void __user *)arg, &cmd,
						sizeof(struct tsra_cp_generic_cmd))) {
					err = -EFAULT;
					TSRA_DEV_LOG_ERROR(
						hsm->cdev_dev,
						"[%s:ERROR] Error copying ioctl buffer back to user",
						__func__);
				}
				break;
			}
			err = tsra_ioctl_hsm_process_generic_ioctl_session(ctxt, hsm,
										&cmd, arg, NULL);
			break;
		}
		case TSRA_CTRL_PATH_ENCRYPT_DECRYPT: {
			struct tsra_tbor_secure_cmd *secure;
			struct tsra_cp_generic_cmd *generic;
			struct tsra_tbor_transport *transport;
			bool has_oob;

			if (!hsm->ctrl->layout->hsm_gen2)
				return -EOPNOTSUPP;
			secure = kzalloc(sizeof(*secure), GFP_KERNEL);
			if (!secure)
				return -ENOMEM;
			if (copy_from_user(secure, (void __user *)arg, sizeof(*secure))) {
				kfree(secure);
				return -EFAULT;
			}
			generic = &secure->data_xfer_cmd.generic_cmd;
			transport = &secure->transport;
			has_oob = secure->data_xfer_cmd.dataxfer_buffers.buffer_cnt != 0;
			err = tsra_hsm_gen2_validate_secure_cmd(secure) ? -EINVAL : 0;
			if (err)
				TSRA_DEV_LOG_ERROR(hsm->cdev_dev,
					"[%s:ERROR] Invalid secure command layout, operation or OOB count/cmdset\n",
					__func__);
			if (!err && has_oob)
				err = tsra_ioctl_hsm_validate_data_xfer_buffers(
					ctxt, &secure->data_xfer_cmd);
			else if (!err)
				err = tsra_ioctl_hsm_validate_generic(
					ctxt, generic, CP_CMD_SESSION_GENERIC);
			if (!err && transport->op == 0) {
				memset(&generic->out, 0, sizeof(generic->out));
				memset(transport, 0, sizeof(*transport));
			} else if (!err) {
				transport->error = 0;
				memset(&generic->out, 0, sizeof(generic->out));
				if (has_oob)
					err = tsra_ioctl_hsm_process_data_xfer(
						ctxt, hsm, &secure->data_xfer_cmd, arg, transport);
				else
					err = tsra_ioctl_hsm_process_generic_ioctl_session(
						ctxt, hsm, generic, arg, transport);
			}
			if (copy_to_user((void __user *)arg, secure, sizeof(*secure)))
				err = -EFAULT;
			kfree(secure);
			break;
		}
		case TSRA_CTRL_PATH_DATA_XFER: {

		TSRA_DEV_LOG_INFO(
				&hsm->pdev->dev,
				"[REMOVE-ME] HSM ioctl: CTRL_PATH_DATA_XFER. hsm=%p arg=%p\n",
				hsm, (void *)arg);

			data_xfer_cmd = kzalloc(sizeof(*data_xfer_cmd), GFP_KERNEL);
			if (!data_xfer_cmd) {
				err = -ENOMEM;
				break;
			}

			err = tsra_ioctl_hsm_validate_data_xfer(ctxt, arg, data_xfer_cmd);

			TSRA_DEV_LOG_INFO(
				&hsm->pdev->dev,
				"[REMOVE-ME] HSM ioctl: Validate Done Err:%d\n",
				err);
				
			if (err) {
				TSRA_DEV_LOG_ERROR(
					&hsm->pdev->dev,
					"HSM ioctl: CTRL_PATH_DATA_XFER. validation of input buffer failed. hsm=%p arg=%p\n",
					hsm, (void *)arg);

				if (copy_to_user((void __user *)arg, data_xfer_cmd,
						sizeof(struct tsra_ctrl_data_xfer_cmd))) {

					err = -EFAULT;

					TSRA_DEV_LOG_ERROR(
						hsm->cdev_dev,
						"[%s:ERROR] Error copying ioctl buffer back to user",
						__func__);
				}

				kfree(data_xfer_cmd);
				break;
			}

			// Process the validated Data Transfer command.
			err = tsra_ioctl_hsm_process_data_xfer(
									ctxt,
									hsm,
									data_xfer_cmd,
									arg, NULL);

			TSRA_DEV_LOG_INFO(
				&hsm->pdev->dev,
				"[REMOVE-ME] HSM ioctl: tsra_ioctl_hsm_process_data_xfer Done Err:%d\n",
				err);

			if (err) {
				TSRA_DEV_LOG_ERROR(
					&hsm->pdev->dev,
					"HSM ioctl: CTRL_PATH_DATA_XFER. processing of data transfer command failed. hsm=%p arg=%p\n",
					hsm, (void *)arg);
			}

			kfree(data_xfer_cmd);

			TSRA_DEV_LOG_INFO(
				&hsm->pdev->dev,
				"[REMOVE-ME] HSM DataXfer ioctl: Done Err:%d\n",
				err);
			
			break;
		}

		case TSRA_AES_DEV_IOCTL_CMD_XTS:
		case TSRA_AES_DEV_IOCTL_CMD_GCM: {
			if (tsra_ctrl_fp_disabled()) {
				TSRA_DEV_LOG_ERROR(
					&hsm->pdev->dev,
					"AES ioctl[%d] rejected: driver loaded with no_fp\n",
					ioctl_value);
				err = -EOPNOTSUPP;
				break;
			}

		err = tsra_aes_dev_ioctl(ctxt, &hsm->ctrl->aes, arg,
					 ioctl_value);
		if (err) {
			TSRA_DEV_LOG_ERROR(
				&hsm->pdev->dev,
				"[TSRA:ERROR] AES:ioctl: aes context:%p AES ioctl[%d] arg = %p ioctl failed err:%d\n",
				&hsm->ctrl->aes, ioctl_value, (void *)arg, err);
			}
			break;
		}


		case TSRA_IOCTL_RESET_DEVICE: {
			err = tsra_ioctl_reset_device(hsm->ctrl, arg);
			if (err) {
				TSRA_DEV_LOG_ERROR(
					&hsm->pdev->dev,
					"[ERROR] TSRA_IOCTL_RESET_DEVICE: ioctl [%d] arg [%p]failed with error {err:%d]\n",
					ioctl_value, (void *)arg, err);
			}
			break;
		}

		// Legacy ioctl where no session information is encoded into the
		// sqe.
	case TSRA_CTRL_PATH_GENERIC_IOCTL: // We do not handle this anymore
	default: {
		TSRA_DEV_LOG_ERROR(&hsm->pdev->dev,
				   "%s. Unknown ioctl code:%d\n", __func__,
				   ioctl_value);

			err = -EBADRQC; // Invalid Request Code
		}
	}
	return err;
}

static int tsra_hsm_dev_close(struct inode *inode, struct file *file)
{
	struct tsra_hsm_fd_ctxt *ctxt =
		(struct tsra_hsm_fd_ctxt *)(file->private_data);

	if (!ctxt) {
		TSRA_LOG_ERROR("%s. Ctxt is NULL. inode:%p file:%p\n",
				 __func__, inode, file);
		return -EINVAL;
	}

	if (!ctxt->hsm) {
		TSRA_LOG_ERROR("%s. HSM is NULL. ctxt: %p inode:%p file:%p\n",
			       __func__, ctxt, inode, file);
		return -EINVAL;
	}

	if (ctxt->owning_task != task_tgid_nr(current)) {
		TSRA_DEV_LOG_ERROR(
			&ctxt->hsm->pdev->dev,
			"File close: Task issuing file close[%d] is not the owner of the file handle[%d]\n",
			task_tgid_nr(current), ctxt->owning_task);

		ctxt->hsm->ctrl->close_by_not_own_proc_cnt += 1;
		return -EINVAL;
	}
	/*
	 * Forcibly close all sessions open on this file handle
	 * Even when the process context is not the owner
	 */
	tsra_hsm_close_sessions(ctxt);
	/* free the lock and the context structure */
	mutex_destroy(&ctxt->lock);
	vfree(ctxt);
	file->private_data = NULL;
	return 0;
}

const struct file_operations tsra_hsm_dev_fops = {
	.owner = THIS_MODULE,
	.open = tsra_hsm_dev_open,
	.unlocked_ioctl = tsra_hsm_dev_ioctl,
	.release = tsra_hsm_dev_close,
};

int tsra_hsm_dev_alloc_minor(struct tsra_hsm *hsm)
{
	int val;
	struct device *dev = &hsm->pdev->dev;

	val = ida_alloc(&tsra_hsm_dev_ida, GFP_KERNEL);
	if (val < 0) {
		TSRA_DEV_LOG_ERROR(dev, "[%s] [ERROR] ida_alloc failed\n",
				   __func__);
		return -EINVAL;
	}

	hsm->major = tsra_hsm_dev_major;
	hsm->minor = val;

	TSRA_DEV_LOG_INFO(
		dev,
		"[%s] [SUCCESS] minor number allocation success. major:%d minor:%d\n",
		__func__, hsm->major, hsm->minor);
	return 0;
}

int tsra_hsm_dev_dealloc_minor(struct tsra_hsm *hsm)
{
	struct device *dev = &hsm->pdev->dev;

	TSRA_DEV_LOG_INFO(dev, "[%s] Freeing up minor number:%d(major :%d)\n",
			  __func__, hsm->minor, hsm->major);
	ida_free(&tsra_hsm_dev_ida, hsm->minor);
	return 0;
}

int tsra_hsm_dev_init(struct tsra_hsm *hsm, const bool abort)
{
	int err;
	dev_t devt;
	struct device *cdev_dev;
	struct device *dev = &hsm->pdev->dev;

	if (true == abort) {
		TSRA_DEV_LOG_INFO(
			dev, "[%s] Executing as part of abort. Doing nothing\n",
			__func__);
		return 0;
	}

	devt = MKDEV(hsm->major, hsm->minor);
	cdev_init(&hsm->cdev, &tsra_hsm_dev_fops);
	hsm->cdev.owner = THIS_MODULE;

	err = cdev_add(&hsm->cdev, devt, 1);
	if (err) {
		TSRA_DEV_LOG_ERROR(dev, "cdev add failed for %s",
				   TSRA_HSM_DEV_NAME);
		goto cdev_add_fail;
	}

	cdev_dev = device_create(tsra_hsm_dev_class, &hsm->pdev->dev, devt,
				 hsm, "tsra%d", hsm->minor);
	if (IS_ERR(cdev_dev)) {
		err = PTR_ERR(cdev_dev);
		TSRA_DEV_LOG_ERROR(dev, "cdev dev create failed for %s",
				   TSRA_HSM_DEV_NAME);
		goto device_create_fail;
	}

	hsm->cdev_dev = cdev_dev;

	return 0;

device_create_fail:
	cdev_del(&hsm->cdev);
cdev_add_fail:
	return err;
}

void tsra_hsm_dev_deinit(struct tsra_hsm *hsm, const bool abort)
{
	if (true == abort)
		return;

	device_del(hsm->cdev_dev);
	cdev_del(&hsm->cdev);
	tsra_hsm_dev_dealloc_minor(hsm);
}

int __init tsra_hsm_dev_mod_init(void)
{
	int err;
	dev_t dev;

#if KERNEL_VERSION(6, 5, 0) > LINUX_VERSION_CODE
	tsra_hsm_dev_class = class_create(THIS_MODULE, TSRA_HSM_DEV_NAME);
#else
	tsra_hsm_dev_class = class_create(TSRA_HSM_DEV_NAME);
#endif
	if (IS_ERR(tsra_hsm_dev_class)) {
		err = PTR_ERR(tsra_hsm_dev_class);
		goto class_create_fail;
	}

	err = alloc_chrdev_region(&dev, 0, TSRA_HSM_DEV_COUNT,
				  TSRA_HSM_DEV_NAME);
	if (err)
		goto alloc_region_fail;

	tsra_hsm_dev_major = MAJOR(dev);

	return 0;

alloc_region_fail:
	class_destroy(tsra_hsm_dev_class);
class_create_fail:
	return err;
}

void __exit tsra_hsm_dev_mod_exit(void)
{
	dev_t dev = MKDEV(tsra_hsm_dev_major, 0);

	unregister_chrdev_region(dev, TSRA_HSM_DEV_COUNT);
	class_destroy(tsra_hsm_dev_class);
}
