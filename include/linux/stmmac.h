/*******************************************************************************

  Header file for stmmac platform data

  Copyright (C) 2009  STMicroelectronics Ltd

  This program is free software; you can redistribute it and/or modify it
  under the terms and conditions of the GNU General Public License,
  version 2, as published by the Free Software Foundation.

  This program is distributed in the hope it will be useful, but WITHOUT
  ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
  FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
  more details.

  You should have received a copy of the GNU General Public License along with
  this program; if not, write to the Free Software Foundation, Inc.,
  51 Franklin St - Fifth Floor, Boston, MA 02110-1301 USA.

  The full GNU General Public License is included in this distribution in
  the file called "COPYING".

  Author: Giuseppe Cavallaro <peppe.cavallaro@st.com>
*******************************************************************************/

#ifndef __STMMAC_PLATFORM_DATA
#define __STMMAC_PLATFORM_DATA

#include <linux/platform_device.h>

/* Maximum number of Memory Transfer Layer (MTL) queues supported by hardware.
 * MTL implements the quality of service functionality and traffic management
 * for both TX and RX paths. Each queue can be configured for different
 * traffic classes.
 */
#define MTL_MAX_RX_QUEUES	8  /* Max receive queues supported */
#define MTL_MAX_TX_QUEUES	8  /* Max transmit queues supported */

/* RX Checksum Offload Engine (COE) types supported by the MAC hardware.
 * - NONE: No checksum offload support
 * - TYPE1: Legacy checksum for IPv4/TCP/UDP
 * - TYPE2: Extended checksum support including IPv6
 */
#define STMMAC_RX_COE_NONE	0  /* Checksum offload disabled */
#define STMMAC_RX_COE_TYPE1	1  /* Basic IPv4 TCP/UDP checksum */
#define STMMAC_RX_COE_TYPE2	2  /* Advanced checksum with IPv6 support */

/* Define the macros for CSR clock range parameters to be passed by
 * platform code.
 * This could also be configured at run time using CPU freq framework. */

/* MDC Clock Selection define*/
#define	STMMAC_CSR_60_100M	0x0	/* MDC = clk_scr_i/42 */
#define	STMMAC_CSR_100_150M	0x1	/* MDC = clk_scr_i/62 */
#define	STMMAC_CSR_20_35M	0x2	/* MDC = clk_scr_i/16 */
#define	STMMAC_CSR_35_60M	0x3	/* MDC = clk_scr_i/26 */
#define	STMMAC_CSR_150_250M	0x4	/* MDC = clk_scr_i/102 */
#define	STMMAC_CSR_250_300M	0x5	/* MDC = clk_scr_i/122 */

/* MTL algorithms identifiers */
#define MTL_TX_ALGORITHM_WRR	0x0
#define MTL_TX_ALGORITHM_WFQ	0x1
#define MTL_TX_ALGORITHM_DWRR	0x2
#define MTL_TX_ALGORITHM_SP	0x3
#define MTL_RX_ALGORITHM_SP	0x4
#define MTL_RX_ALGORITHM_WSP	0x5

/* RX/TX Queue Mode */
#define MTL_QUEUE_AVB		0x0
#define MTL_QUEUE_DCB		0x1

/* The MDC clock could be set higher than the IEEE 802.3
 * specified frequency limit 0f 2.5 MHz, by programming a clock divider
 * of value different than the above defined values. The resultant MDIO
 * clock frequency of 12.5 MHz is applicable for the interfacing chips
 * supporting higher MDC clocks.
 * The MDC clock selection macros need to be defined for MDC clock rate
 * of 12.5 MHz, corresponding to the following selection.
 */
#define STMMAC_CSR_I_4		0x8	/* clk_csr_i/4 */
#define STMMAC_CSR_I_6		0x9	/* clk_csr_i/6 */
#define STMMAC_CSR_I_8		0xA	/* clk_csr_i/8 */
#define STMMAC_CSR_I_10		0xB	/* clk_csr_i/10 */
#define STMMAC_CSR_I_12		0xC	/* clk_csr_i/12 */
#define STMMAC_CSR_I_14		0xD	/* clk_csr_i/14 */
#define STMMAC_CSR_I_16		0xE	/* clk_csr_i/16 */
#define STMMAC_CSR_I_18		0xF	/* clk_csr_i/18 */

/* AXI DMA Burst length supported */
#define DMA_AXI_BLEN_4		(1 << 1)
#define DMA_AXI_BLEN_8		(1 << 2)
#define DMA_AXI_BLEN_16		(1 << 3)
#define DMA_AXI_BLEN_32		(1 << 4)
#define DMA_AXI_BLEN_64		(1 << 5)
#define DMA_AXI_BLEN_128	(1 << 6)
#define DMA_AXI_BLEN_256	(1 << 7)
#define DMA_AXI_BLEN_ALL (DMA_AXI_BLEN_4 | DMA_AXI_BLEN_8 | DMA_AXI_BLEN_16 \
			| DMA_AXI_BLEN_32 | DMA_AXI_BLEN_64 \
			| DMA_AXI_BLEN_128 | DMA_AXI_BLEN_256)

/* Platfrom data for platform device structure's platform_data field */

struct stmmac_mdio_bus_data {
	int (*phy_reset)(void *priv);
	unsigned int phy_mask;
	int *irqs;
	int probed_phy_irq;
#ifdef CONFIG_OF
	int reset_gpio, active_low;
	u32 delays[3];
#endif
};

struct stmmac_dma_cfg {
	int pbl;
	int txpbl;
	int rxpbl;
	bool pblx8;
	int fixed_burst;
	int mixed_burst;
	bool aal;
};

#define AXI_BLEN	7
struct stmmac_axi {
	bool axi_lpi_en;
	bool axi_xit_frm;
	u32 axi_wr_osr_lmt;
	u32 axi_rd_osr_lmt;
	bool axi_kbbe;
	u32 axi_blen[AXI_BLEN];
	bool axi_fb;
	bool axi_mb;
	bool axi_rb;
};

struct stmmac_rxq_cfg {
	u8 mode_to_use;
	u32 chan;
	u8 pkt_route;
	bool use_prio;
	u32 prio;
};

struct stmmac_txq_cfg {
	u32 weight;
	u8 mode_to_use;
	/* Credit Base Shaper parameters */
	u32 send_slope;
	u32 idle_slope;
	u32 high_credit;
	u32 low_credit;
	bool use_prio;
	u32 prio;
};

struct plat_stmmacenet_data {
    /* 基础配置 */
    int bus_id;                     /* 总线ID标识符 */
    int phy_addr;                   /* PHY设备地址 */
    int interface;                  /* PHY接口类型(RGMII/RMII等) */
    
    /* MDIO总线配置 */
    struct stmmac_mdio_bus_data *mdio_bus_data;  /* MDIO总线配置数据 */
    struct device_node *phy_node;   /* PHY设备节点 */
    struct device_node *mdio_node;  /* MDIO总线节点 */
    
    /* DMA配置 */
    struct stmmac_dma_cfg *dma_cfg; /* DMA控制器配置 */
    int clk_csr;                    /* CSR时钟范围配置 */
    
    /* 功能特性标志 */
    int has_gmac;                   /* 是否支持GMAC功能 */
    int enh_desc;                   /* 是否使用增强型描述符 */
    int tx_coe;                     /* 发送校验和卸载引擎类型 */
    int rx_coe;                     /* 接收校验和卸载引擎类型 */
    int bugged_jumbo;               /* 是否存在巨型帧bug */
    int pmt;                        /* 电源管理功能支持 */
    
    /* DMA模式配置 */
    int force_sf_dma_mode;          /* 强制使用单帧DMA模式 */
    int force_thresh_dma_mode;      /* 强制使用阈值DMA模式 */
    int riwt_off;                   /* 接收中断看门狗定时器偏移 */
    
    /* 网络参数限制 */
    int max_speed;                  /* 最大支持速度 */
    int maxmtu;                     /* 最大MTU大小 */
    int multicast_filter_bins;      /* 多播过滤器数量 */
    int unicast_filter_entries;     /* 单播过滤器条目数 */
    
    /* FIFO配置 */
    int tx_fifo_size;               /* 发送FIFO大小 */
    int rx_fifo_size;               /* 接收FIFO大小 */
    
    /* 队列配置 */
    u32 rx_queues_to_use;          /* 使用的接收队列数 */
    u32 tx_queues_to_use;          /* 使用的发送队列数 */
    u8 rx_sched_algorithm;          /* 接收队列调度算法 */
    u8 tx_sched_algorithm;          /* 发送队列调度算法 */
    struct stmmac_rxq_cfg rx_queues_cfg[MTL_MAX_RX_QUEUES];  /* 接收队列配置 */
    struct stmmac_txq_cfg tx_queues_cfg[MTL_MAX_TX_QUEUES];  /* 发送队列配置 */
    
    /* 回调函数 */
    void (*fix_mac_speed)(void *priv, unsigned int speed);  /* MAC速度修正函数 */
    int (*init)(struct platform_device *pdev, void *priv);  /* 平台初始化函数 */
    void (*exit)(struct platform_device *pdev, void *priv); /* 平台退出函数 */
    struct mac_device_info *(*setup)(void *priv);           /* MAC设置函数 */
    
    /* 平台私有数据 */
    void *bsp_priv;                 /* 板级支持包私有数据 */
    
    /* 时钟资源 */
    struct clk *stmmac_clk;         /* MAC主时钟 */
    struct clk *pclk;               /* 外设时钟 */
    struct clk *clk_ptp_ref;        /* PTP参考时钟 */
    unsigned int clk_ptp_rate;      /* PTP时钟频率 */
    unsigned int clk_ref_rate;      /* 参考时钟频率 */
    
    /* 复位控制 */
    struct reset_control *stmmac_rst; /* MAC复位控制器 */
    
    /* AXI配置 */
    struct stmmac_axi *axi;         /* AXI总线配置 */
    
    /* 特定平台支持 */
    int has_gmac4;                  /* 是否支持GMAC4特性 */
    bool has_sun8i;                 /* 是否为全志H3/H5等平台 */
    bool tso_en;                    /* 是否启用TCP分段卸载 */
    int mac_port_sel_speed;         /* MAC端口速度选择 */
    bool en_tx_lpi_clockgating;     /* 是否启用发送LPI时钟门控 */
};
#endif
