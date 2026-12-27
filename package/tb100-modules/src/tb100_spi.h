// SPDX-License-Identifier: GPL-2.0
/*
 * Abilis Systems TB100 SPI controller driver definitions
 * Reconstructed for Linux 3.10.x (ARC architecture, 8KB PAGE_SIZE)
 */

#ifndef _SPI_TB100_H
#define _SPI_TB100_H

#include <linux/types.h>
#include <linux/list.h>
#include <linux/scatterlist.h>
#include <linux/spi/spi.h>
#include <linux/platform_device.h>
#include <linux/clk.h>
#include <linux/dmapool.h>
#include <linux/debugfs.h>

#define DRIVER_NAME		"tb100_spi"
#define NUM_LLI_DESC		16
#define DUMMY_BUF_SIZE		64

/* Hardware Register Offsets */
#define SPI_CTRL		0x00
#define SPI_STAT		0x04
#define SPI_TX_LEN		0x08
#define SPI_RX_LEN		0x0c
#define SPI_CS_EN		0x10
#define SPI_CLK_DIV		0x18
#define SPI_IRQ_STAT		0x1c
#define SPI_IRQ_MASK		0x20
#define SPI_IRQ_EN		0x24
#define SPI_TX_DMA_ADDR		0x28
#define SPI_TX_LLI_ADDR		0x2c
#define SPI_TX_LLI_CTRL		0x30
#define SPI_RX_DMA_ADDR		0x40
#define SPI_RX_LLI_ADDR		0x44
#define SPI_RX_LLI_CTRL		0x48
#define SPI_ERR_ADDR		0x50
#define SPI_ERR_DATA		0x5c
#define SPI_VERSION		0x68
#define SPI_FIFO_CFG		0x6c
#define SPI_DMA_CFG		0x70

/* Status / IRQ Bits */
#define SPI_STAT_DONE		BIT(4)	/* 0x10 */
#define SPI_STAT_XFERR		BIT(5)	/* 0x20 */

/* DMA LLI Control Flags */
#define LLI_CTRL_NEXT_VALID	BIT(0)
#define LLI_CTRL_DEFAULT	0x438
#define LLI_CTRL_SINGLE		0x439
#define LLI_CTRL_DUMMY_FLAG	0x40000

/*
 * DMA Linked List Item (size: 0x1c = 28 bytes)
 */
struct tb100_spi_lli {
	u32 addr;			/* +0x00: DMA bus address */
	u32 reserved;			/* +0x04: next LLI DMA handle */
	u32 ctrl;			/* +0x08: length << 12 | flags */
	u32 in_use;			/* +0x0c: 1 = active, 0 = free */
	struct list_head list;		/* +0x10: linked list node */
	dma_addr_t dma_handle;		/* +0x18: physical DMA address of this LLI */
};

/*
 * Per-transfer context allocated from slab cache (size: ~0x8c bytes)
 */
struct tb100_spi_xfer {
	struct spi_message *msg;	/* +0x00 */
	void *rx_tail_buf;		/* +0x04: CPU ptr for unaligned RX tail */
	u32 rx_tail_len;		/* +0x08: length of unaligned RX tail */
	u8 dummy_buf[DUMMY_BUF_SIZE];	/* +0x0c: 64-byte bounce buffer */
	u32 tx_bytes;			/* +0x4c */
	u32 rx_bytes;			/* +0x50 */
	struct list_head tx_lli_list;	/* +0x54 */
	struct sg_table tx_sgt;		/* +0x5c */
	struct list_head rx_lli_list;	/* +0x6c */
	struct sg_table rx_sgt;		/* +0x74 */
	struct list_head queue_entry;	/* +0x84 */
};

/*
 * Controller private data (size: 0x78 = 120 bytes)
 */
struct tb100_spi {
	struct spi_master *master;	/* +0x00 */
	struct platform_device *pdev;	/* +0x04 */
	u16 hw_version;			/* +0x08 */
	u8 fifo_depth;			/* +0x0a */
	u8 fifo_depth_copy;		/* +0x0b */
	u8 dma_cfg_b2;			/* +0x0c */
	u8 dma_cfg_b1;			/* +0x0d */
	u8 dma_cfg_b0;			/* +0x0e */
	u8 min_rx_dma_len;		/* +0x0f */
	struct list_head xfer_queue;	/* +0x10 */
	struct dma_pool *lli_pool;	/* +0x18 */
	struct tb100_spi_lli *lli[NUM_LLI_DESC]; /* +0x1c .. +0x58 */
	struct clk *clk;		/* +0x5c */
	u32 clk_div;			/* +0x60 */
	u32 target_speed_hz;		/* +0x64 */
	u32 actual_speed_hz;		/* +0x68 */
	void __iomem *regs;		/* +0x6c */
	int irq;			/* +0x70 */
	struct dentry *debugfs_dir;	/* +0x74 */
};

#endif /* _SPI_TB100_H */

