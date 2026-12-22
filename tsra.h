/* SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef _LINUX_TSRA_H
#define _LINUX_TSRA_H

#include <linux/kernel.h>
#include <linux/pci.h>
#include "tsra_ctrl.h"
#include "tsra_mgmt.h"
#include "tsra_mgmt_if_dev.h"
#include "tsra_log.h"
#include "tsra_abort.h"

#define TSRA_DRIVER_VERSION "3.2.165.1"

/**
 * struct tsra_hw_layout - Device specific layout of the PCI/queue interface.
 *
 * Selected from the PCI device ID. Everything that differs between device
 * generations lives here; the remaining code is generation agnostic.
 *
 * @bar0_len:	Size of the controller register BAR
 * @db_reg_count: Number of stride-sized doorbell slots in BAR2
 * @bar4_len:	Size of the MSI-X table/PBA BAR
 * @aes_ioq_id_start: Queue ID of the first AES (bulk crypto) queue
 * @max_msix_cnt: Maximum number of MSI-X vectors to allocate per function
 * @aes_msix_start: First MSI-X vector assigned to AES (bulk crypto) queues
 * @cp_sqe_pow2: log2 of the HSM (control path) submission entry size
 *		reported by Identify
 * @cp_cqe_pow2: log2 of the HSM completion entry size reported by Identify
 * @fp_cqe_pow2: log2 of the AES (fast path) completion queue entry size
 *		reported by Identify
 * @hsm_gen2:	The HSM queues use the 128 byte Gen2 submission and 64 byte
 *		Gen2 completion entries. The command code keeps building the
 *		legacy 64/16 byte entries; the HSM queue converts them.
 */
struct tsra_hw_layout {
	resource_size_t bar0_len;
	u32 db_reg_count;
	resource_size_t bar4_len;
	u16 aes_ioq_id_start;
	u8 max_msix_cnt;
	u8 aes_msix_start;
	u8 cp_sqe_pow2;
	u8 cp_cqe_pow2;
	u8 fp_cqe_pow2;
	bool hsm_gen2;
};

extern const struct tsra_hw_layout tsra_hw_layout_gen1;
extern const struct tsra_hw_layout tsra_hw_layout_gen2;

struct tsra_dev {
	struct pci_dev *pdev;
	const struct tsra_hw_layout *layout;
	void __iomem *bar0;
	void __iomem *bar2;
	void __iomem *bar4;
	size_t irq_cnt;
	struct tsra_ctrl ctrl;
	struct tsra_mgmt mgmt;
};

int __init tsra_ctrl_dev_mod_init(void);
void __exit tsra_ctrl_dev_mod_exit(void);

int __init tsra_hsm_dev_mod_init(void);
void __exit tsra_hsm_dev_mod_exit(void);

int __init tsra_aes_dev_mod_init(void);

int __init tsra_mgmt_if_dev_mod_init(void);
void __exit tsra_mgmt_if_dev_mod_exit(void);

#endif // _LINUX_TSRA_H
