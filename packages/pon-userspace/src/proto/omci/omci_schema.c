/* SPDX-License-Identifier: GPL-2.0-only */
#include "omci_internal.h"

#define ACT_BIT(a) (1u << (a))

#define ACTIONS_GET    ACT_BIT(OMCI_ACTION_GET)
#define ACTIONS_ONU_RW (ACT_BIT(OMCI_ACTION_GET) | ACT_BIT(OMCI_ACTION_SET))
#define ACTIONS_OLT_RW (ACT_BIT(OMCI_ACTION_CREATE) | ACT_BIT(OMCI_ACTION_DELETE) | \
			ACT_BIT(OMCI_ACTION_GET) | ACT_BIT(OMCI_ACTION_SET))
#define ACTIONS_OLT_TABLE (ACTIONS_OLT_RW | ACT_BIT(OMCI_ACTION_GET_NEXT) | \
			   ACT_BIT(OMCI_ACTION_SET_TABLE))
#define ACTIONS_PM (ACTIONS_OLT_RW | ACT_BIT(OMCI_ACTION_GET_CURRENT_DATA))

#define A_RO(idx, len)       { (idx), OMCI_ACCESS_RO, OMCI_ATTR_SCALAR, (len), OMCI_CREATE_NONE, 0u, NULL, 0u, true }
#define A_RW(idx, len)       { (idx), OMCI_ACCESS_RW, OMCI_ATTR_SCALAR, (len), OMCI_CREATE_NONE, 0u, NULL, 0u, true }
#define A_RO_RT(idx, len)    { (idx), OMCI_ACCESS_RO, OMCI_ATTR_SCALAR, (len), OMCI_CREATE_NONE, 0u, NULL, 0u, false }
#define A_RO_REQ(idx, len, off) { (idx), OMCI_ACCESS_RO, OMCI_ATTR_SCALAR, (len), OMCI_CREATE_REQUIRED, (off), NULL, 0u, true }
#define A_RW_REQ(idx, len, off) { (idx), OMCI_ACCESS_RW, OMCI_ATTR_SCALAR, (len), OMCI_CREATE_REQUIRED, (off), NULL, 0u, true }
#define A_RW_OPT(idx, len, off) { (idx), OMCI_ACCESS_RW, OMCI_ATTR_SCALAR, (len), OMCI_CREATE_OPTIONAL, (off), NULL, 0u, true }
#define A_RO_DEF(idx, len, def) { (idx), OMCI_ACCESS_RO, OMCI_ATTR_SCALAR, (len), OMCI_CREATE_NONE, 0u, (def), sizeof(def), true }
#define A_RW_DEF(idx, len, def) { (idx), OMCI_ACCESS_RW, OMCI_ATTR_SCALAR, (len), OMCI_CREATE_NONE, 0u, (def), sizeof(def), true }
#define A_RO_TBL(idx, rlen)  { (idx), OMCI_ACCESS_RO, OMCI_ATTR_TABLE, (rlen), OMCI_CREATE_NONE, 0u, NULL, 0u, false }
#define A_RW_TBL(idx, rlen)  { (idx), OMCI_ACCESS_RW, OMCI_ATTR_TABLE, (rlen), OMCI_CREATE_NONE, 0u, NULL, 0u, false }

#define ARR_LEN(a) (sizeof(a) / sizeof((a)[0]))

static const uint8_t DEF_UNUSED_U16[2] = { 0xff, 0xff };
static const uint8_t DEF_TPID[2] = { 0x81, 0x00 };
static const uint8_t DEF_EXT_VLAN_MAX[2] = { 0x00, 0x20 };
static const uint8_t DEF_ONE_U8[1] = { 0x01 };
static const uint8_t DEF_PQ_MAX_SIZE[2] = { 0x00, 0x04 };
static const uint8_t DEF_SEC_KEY_LEN[2] = { 0x00, 0x80 };

static const omci_attr_def_t ONU_DATA_ATTRS[] = {
	A_RW(1, 1),
};

static const omci_attr_def_t CARDHOLDER_ATTRS[] = {
	A_RO(1, 1), A_RW(2, 1), A_RW(3, 1), A_RW(4, 20), A_RO(5, 20),
	A_RW(6, 1), A_RW(7, 1), A_RW(8, 1), A_RW(9, 1),
};

static const omci_attr_def_t CIRCUIT_PACK_ATTRS[] = {
	A_RO(1, 1), A_RO(2, 1), A_RO(3, 8), A_RO(4, 14), A_RO(5, 4),
	A_RW(6, 1), A_RO(7, 1), A_RO(8, 1), A_RO(9, 20), A_RW(10, 1),
	A_RO(11, 1), A_RO(12, 1), A_RO(13, 1), A_RW(14, 4),
};

static const omci_attr_def_t SOFTWARE_IMAGE_ATTRS[] = {
	A_RO(1, 14), A_RO(2, 1), A_RO(3, 1), A_RO(4, 1),
};

static const omci_attr_def_t ETHERNET_UNI_ATTRS[] = {
	A_RW(1, 1), A_RO(2, 1), A_RW(3, 1), A_RW(4, 1), A_RW(5, 1),
	A_RO(6, 1), A_RO(7, 1), A_RW(8, 2), A_RW(9, 1), A_RW(10, 2),
	A_RW(11, 1), A_RW(12, 1), A_RW(13, 1), A_RW(14, 1), A_RW(15, 1),
};

static const omci_attr_def_t MAC_BRIDGE_SERVICE_ATTRS[] = {
	A_RW_REQ(1, 1, 0), A_RW_REQ(2, 1, 1), A_RW_REQ(3, 1, 2), A_RW_REQ(4, 2, 3),
	A_RW_REQ(5, 2, 5), A_RW_REQ(6, 2, 7), A_RW_REQ(7, 2, 9), A_RW_REQ(8, 1, 11),
	A_RW_REQ(9, 1, 12), A_RW_REQ(10, 4, 13),
};

static const omci_attr_def_t MAC_BRIDGE_PORT_ATTRS[] = {
	A_RW_REQ(1, 2, 0), A_RW_REQ(2, 1, 2), A_RW_REQ(3, 1, 3), A_RW_REQ(4, 2, 4),
	A_RW_REQ(5, 2, 6), A_RW_REQ(6, 2, 8), A_RW_REQ(7, 1, 10), A_RW_REQ(8, 1, 11),
	A_RW_REQ(9, 1, 12), A_RO(10, 6),
	A_RW_DEF(11, 2, DEF_UNUSED_U16),
	A_RW_DEF(12, 2, DEF_UNUSED_U16),
	A_RW_REQ(13, 1, 13),
};

static const omci_attr_def_t FILTER_PREASSIGN_ATTRS[] = {
	A_RW(1, 1), A_RW(2, 1), A_RW(3, 1), A_RW(4, 1), A_RW(5, 1),
	A_RW(6, 1), A_RW(7, 1), A_RW(8, 1), A_RW(9, 1), A_RW(10, 1),
};

static const omci_attr_def_t VLAN_FILTER_ATTRS[] = {
	A_RW_REQ(1, 24, 0), A_RW_REQ(2, 1, 24), A_RW_REQ(3, 1, 25),
};

static const omci_attr_def_t IEEE_8021P_MAPPER_ATTRS[] = {
	A_RW_REQ(1, 2, 0), A_RW_REQ(2, 2, 2), A_RW_REQ(3, 2, 4), A_RW_REQ(4, 2, 6),
	A_RW_REQ(5, 2, 8), A_RW_REQ(6, 2, 10), A_RW_REQ(7, 2, 12), A_RW_REQ(8, 2, 14),
	A_RW_REQ(9, 2, 16), A_RW_REQ(10, 1, 18), A_RW(11, 24),
	A_RW_REQ(12, 1, 19), A_RW_OPT(13, 1, 20),
};

static const omci_attr_def_t OLT_G_ATTRS[] = {
	A_RW(1, 4), A_RW(2, 20), A_RW(3, 14), A_RW(4, 14),
};

static const omci_attr_def_t POWER_SHEDDING_ATTRS[] = {
	A_RW(1, 2), A_RW(2, 2), A_RW(4, 2), A_RW(5, 2), A_RW(6, 2),
	A_RW(7, 2), A_RW(8, 2), A_RW(9, 2), A_RW(10, 2), A_RW(11, 2),
	A_RO(12, 1),
};

static const omci_attr_def_t EXTENDED_VLAN_ATTRS[] = {
	A_RW_REQ(1, 1, 0),
	A_RO_DEF(2, 2, DEF_EXT_VLAN_MAX),
	A_RW_DEF(3, 2, DEF_TPID),
	A_RW_DEF(4, 2, DEF_TPID),
	A_RW(5, 1),
	A_RW_TBL(6, 16),
	A_RW_REQ(7, 2, 1),
	A_RW(8, 24),
};

static const omci_attr_def_t ONU_G_ATTRS[] = {
	A_RO(1, 4), A_RO(2, 14), A_RO(3, 8), A_RO(4, 1), A_RO(5, 1),
	A_RW(6, 1), A_RW(7, 1), A_RO(8, 1), A_RO(9, 1), A_RO(10, 24),
	A_RO(11, 12), A_RW(12, 1), A_RO(13, 1),
};

static const omci_attr_def_t ONU2_G_ATTRS[] = {
	A_RO(1, 20), A_RO(2, 1), A_RO(3, 2), A_RO(4, 1), A_RW(5, 1),
	A_RO(6, 2), A_RO(7, 1), A_RO(8, 1), A_RO(9, 2), A_RO(10, 4),
	A_RO(11, 2), A_RW(12, 1), A_RO(13, 2), A_RW(14, 2),
};

static const omci_attr_def_t TCONT_ATTRS[] = {
	A_RW_DEF(1, 2, DEF_UNUSED_U16),
	A_RO_DEF(2, 1, DEF_ONE_U8),
	A_RW(3, 1),
};

static const omci_attr_def_t ANI_G_ATTRS[] = {
	A_RO(1, 1), A_RO(2, 2), A_RW(3, 2), A_RO(4, 1), A_RO(5, 1),
	A_RW(6, 1), A_RW(7, 1), A_RW(8, 1), A_RW(9, 1), A_RO(10, 2),
	A_RW(11, 1), A_RW(12, 1), A_RO(13, 2), A_RO(14, 2), A_RW(15, 1),
	A_RW(16, 1),
	/* The OMCI attribute mask addresses these first 16 attributes. */
};

static const omci_attr_def_t UNI_G_ATTRS[] = {
	A_RO(1, 2), A_RW(2, 1), A_RO(3, 1), A_RW(4, 2), A_RW(5, 2),
};

static const omci_attr_def_t GEM_INTERWORKING_ATTRS[] = {
	A_RW_REQ(1, 2, 0), A_RW_REQ(2, 1, 2), A_RW_REQ(3, 2, 3), A_RW_REQ(4, 2, 5),
	A_RO(5, 1), A_RO(6, 1), A_RW_REQ(7, 2, 7), A_RW(8, 1),
};

static const omci_attr_def_t GEM_PORT_ATTRS[] = {
	A_RW_REQ(1, 2, 0), A_RW_REQ(2, 2, 2), A_RW_REQ(3, 1, 4), A_RW_REQ(4, 2, 5),
	A_RW_REQ(5, 2, 7), A_RO(6, 1), A_RW_REQ(7, 2, 9), A_RO(8, 1),
	A_RW_REQ(9, 2, 11), A_RW(10, 1),
};

static const omci_attr_def_t GAL_PROFILE_ATTRS[] = {
	A_RW_REQ(1, 2, 0),
};

static const omci_attr_def_t PRIORITY_QUEUE_ATTRS[] = {
	A_RO(1, 1),
	A_RO_DEF(2, 2, DEF_UNUSED_U16),
	A_RW_DEF(3, 2, DEF_PQ_MAX_SIZE),
	A_RW(6, 4), A_RW(7, 2),
	A_RW_DEF(8, 1, DEF_ONE_U8),
	A_RW(9, 2), A_RW(10, 4),
	A_RW_DEF(11, 2, DEF_UNUSED_U16),
	A_RW(12, 2),
};

static const omci_attr_def_t TRAFFIC_SCHEDULER_ATTRS[] = {
	A_RW(1, 2), A_RO(2, 2),
	A_RW_DEF(3, 1, DEF_ONE_U8),
	A_RW(4, 1),
};

static const omci_attr_def_t TRAFFIC_DESCRIPTOR_ATTRS[] = {
	A_RW_REQ(1, 4, 0), A_RW_REQ(2, 4, 4), A_RW_REQ(3, 4, 8), A_RW_REQ(4, 4, 12),
	A_RW_REQ(5, 1, 16), A_RW_REQ(6, 1, 17), A_RW_REQ(7, 1, 18), A_RO_REQ(8, 1, 19),
};

static const omci_attr_def_t MULTICAST_GEM_ATTRS[] = {
	A_RW_REQ(1, 2, 0), A_RW_REQ(2, 1, 2), A_RW_REQ(3, 2, 3), A_RW_REQ(4, 2, 5),
	A_RO(5, 1), A_RO(6, 1), A_RW_REQ(7, 2, 7), A_RW_REQ(8, 1, 9),
	A_RW_TBL(9, 12),
};

static const omci_attr_def_t OMCI_ATTRS[] = {
	A_RO_TBL(1, 2), A_RO_TBL(2, 1),
};

static const omci_attr_def_t MULTICAST_OPERATIONS_ATTRS[] = {
	A_RW_REQ(1, 1, 0), A_RW_REQ(2, 1, 1), A_RW_REQ(3, 1, 2), A_RW_REQ(4, 2, 3),
	A_RW_REQ(5, 1, 5), A_RW_REQ(6, 4, 6), A_RW_TBL(7, 24), A_RW_TBL(8, 24),
	A_RO_TBL(9, 1), A_RW_REQ(10, 1, 10), A_RW_REQ(11, 4, 11), A_RW_REQ(12, 4, 15),
	A_RW_REQ(13, 4, 19), A_RW(14, 4), A_RW(15, 1), A_RW_REQ(16, 3, 23),
};

static const omci_attr_def_t MULTICAST_SUBSCRIBER_ATTRS[] = {
	A_RW_REQ(1, 1, 0), A_RW_REQ(2, 2, 1), A_RW_REQ(3, 2, 3), A_RW_REQ(4, 4, 5),
	A_RW_REQ(5, 1, 9),
};

static const omci_attr_def_t MULTICAST_MONITOR_ATTRS[] = {
	A_RW_REQ(1, 1, 0), A_RO(2, 4), A_RO(3, 4), A_RO(4, 4),
	A_RO_TBL(5, 1), A_RO_TBL(6, 1),
};

static const omci_attr_def_t VEIP_ATTRS[] = {
	A_RW(1, 1), A_RO(2, 1), A_RW(3, 25),
	A_RW_DEF(4, 2, DEF_UNUSED_U16),
	A_RO(5, 2),
};

static const omci_attr_def_t ENHANCED_SECURITY_ATTRS[] = {
	A_RW(1, 16), A_RW_TBL(2, 17), A_RW(3, 1),
	A_RO_DEF(4, 1, DEF_ONE_U8),
	A_RO_TBL(5, 16), A_RO_TBL(6, 16), A_RW_TBL(7, 17), A_RW(8, 1),
	A_RO(9, 1), A_RO(10, 16), A_RW_TBL(11, 18),
	A_RO_DEF(12, 2, DEF_SEC_KEY_LEN),
};

static const omci_attr_def_t CTC_LOID_ATTRS[] = {
	A_RO(1, 4), A_RO(2, 24), A_RO(3, 12), A_RW(4, 1),
};

static const omci_attr_def_t THRESHOLD_ATTRS[] = {
	A_RW_REQ(1, 4, 0), A_RW_REQ(2, 4, 4), A_RW_REQ(3, 4, 8), A_RW_REQ(4, 4, 12),
	A_RW_REQ(5, 4, 16), A_RW_REQ(6, 4, 20), A_RW_REQ(7, 4, 24),
};

static const omci_attr_def_t ETHERNET_PM_ATTRS[] = {
	A_RO(1, 1), A_RW_REQ(2, 2, 0),
	A_RO_RT(3, 4), A_RO_RT(4, 4), A_RO_RT(5, 4), A_RO_RT(6, 4), A_RO_RT(7, 4),
	A_RO_RT(8, 4), A_RO_RT(9, 4), A_RO_RT(10, 4), A_RO_RT(11, 4), A_RO_RT(12, 4),
	A_RO_RT(13, 4), A_RO_RT(14, 4), A_RO_RT(15, 4), A_RO_RT(16, 4),
};

static const omci_attr_def_t ETHERNET_PM_2_ATTRS[] = {
	A_RO(1, 1), A_RW_REQ(2, 2, 0), A_RO_RT(3, 4),
};

static const omci_attr_def_t GEM_PORT_PM_ATTRS[] = {
	A_RO(1, 1), A_RW_REQ(2, 2, 0),
	A_RO_RT(3, 4), A_RO_RT(4, 4), A_RO_RT(5, 8), A_RO_RT(6, 8),
	A_RO_RT(7, 8), A_RO_RT(8, 4), A_RO_RT(9, 8),
};

static const omci_attr_def_t FEC_PM_ATTRS[] = {
	A_RO(1, 1), A_RW_REQ(2, 2, 0),
	A_RO_RT(3, 4), A_RO_RT(4, 4), A_RO_RT(5, 4), A_RO_RT(6, 4), A_RO_RT(7, 2),
};

static const omci_attr_def_t MAC_BRIDGE_PORT_PM_ATTRS[] = {
	A_RO(1, 1), A_RW_REQ(2, 2, 0),
	A_RO_RT(3, 4), A_RO_RT(4, 4), A_RO_RT(5, 4), A_RO_RT(6, 4), A_RO_RT(7, 4),
};

/* Attribute 2 is the 16-byte control block: threshold data, parent ME, accumulation and direction controls. */
static const omci_attr_def_t ETHERNET_FRAME_EXTENDED_PM_ATTRS[] = {
	A_RO(1, 1), A_RW_REQ(2, 16, 0),
	A_RO_RT(3, 4), A_RO_RT(4, 4), A_RO_RT(5, 4), A_RO_RT(6, 4), A_RO_RT(7, 4),
	A_RO_RT(8, 4), A_RO_RT(9, 4), A_RO_RT(10, 4), A_RO_RT(11, 4), A_RO_RT(12, 4),
	A_RO_RT(13, 4), A_RO_RT(14, 4), A_RO_RT(15, 4), A_RO_RT(16, 4),
};

/* Vendor class 351 behaves like a PM ME whose only create field is the threshold data pointer. */
static const omci_attr_def_t VENDOR_351_ATTRS[] = {
	A_RO(1, 1), A_RW_REQ(2, 2, 0),
};

static const omci_attr_def_t VENDOR_65330_ATTRS[] = {
	A_RW(1, 1), A_RW(2, 1), A_RW(3, 1), A_RW(4, 1),
};

/* Class 65346 uses empty Create requests followed by mask 0x0003. */
static const omci_attr_def_t VENDOR_65346_ATTRS[] = {
	A_RW(15, 1), A_RW(16, 1),
};

static const omci_attr_def_t ONU_CAPABILITY_ATTRS[] = {
	A_RO(1, 4), A_RO(2, 1), A_RO(3, 1), A_RO(4, 1),
};

/* Strictly sorted by class_id for binary search. */
static const omci_me_def_t MANAGED_ENTITIES[] = {
	{
		OMCI_CLASS_ONU_DATA, "ONU data", OMCI_ORIGIN_ONU,
		ACTIONS_ONU_RW | ACT_BIT(OMCI_ACTION_MIB_UPLOAD) |
		ACT_BIT(OMCI_ACTION_MIB_UPLOAD_NEXT) | ACT_BIT(OMCI_ACTION_MIB_RESET) |
		ACT_BIT(OMCI_ACTION_GET_ALL_ALARMS) | ACT_BIT(OMCI_ACTION_GET_ALL_ALARMS_NEXT),
		ONU_DATA_ATTRS, ARR_LEN(ONU_DATA_ATTRS),
	},
	{
		OMCI_CLASS_CARDHOLDER, "Cardholder", OMCI_ORIGIN_ONU,
		ACTIONS_ONU_RW, CARDHOLDER_ATTRS, ARR_LEN(CARDHOLDER_ATTRS),
	},
	{
		OMCI_CLASS_CIRCUIT_PACK, "Circuit pack", OMCI_ORIGIN_ONU,
		ACTIONS_ONU_RW, CIRCUIT_PACK_ATTRS, ARR_LEN(CIRCUIT_PACK_ATTRS),
	},
	{
		OMCI_CLASS_SOFTWARE_IMAGE, "Software image", OMCI_ORIGIN_ONU,
		ACTIONS_GET, SOFTWARE_IMAGE_ATTRS, ARR_LEN(SOFTWARE_IMAGE_ATTRS),
	},
	{
		OMCI_CLASS_PPTP_ETHERNET_UNI, "PPTP Ethernet UNI", OMCI_ORIGIN_ONU,
		ACTIONS_ONU_RW, ETHERNET_UNI_ATTRS, ARR_LEN(ETHERNET_UNI_ATTRS),
	},
	{
		OMCI_CLASS_ETHERNET_PM_HISTORY_DATA, "Ethernet PM history data", OMCI_ORIGIN_OLT,
		ACTIONS_PM, ETHERNET_PM_ATTRS, ARR_LEN(ETHERNET_PM_ATTRS),
	},
	{
		OMCI_CLASS_MAC_BRIDGE_SERVICE_PROFILE, "MAC bridge service profile", OMCI_ORIGIN_OLT,
		ACTIONS_OLT_RW, MAC_BRIDGE_SERVICE_ATTRS, ARR_LEN(MAC_BRIDGE_SERVICE_ATTRS),
	},
	{
		OMCI_CLASS_MAC_BRIDGE_PORT_CONFIG_DATA, "MAC bridge port configuration data", OMCI_ORIGIN_OLT,
		ACTIONS_OLT_RW, MAC_BRIDGE_PORT_ATTRS, ARR_LEN(MAC_BRIDGE_PORT_ATTRS),
	},
	{
		OMCI_CLASS_MAC_BRIDGE_PORT_PM_HISTORY_DATA, "MAC bridge port PM history data", OMCI_ORIGIN_OLT,
		ACTIONS_PM, MAC_BRIDGE_PORT_PM_ATTRS, ARR_LEN(MAC_BRIDGE_PORT_PM_ATTRS),
	},
	{
		OMCI_CLASS_MAC_BRIDGE_PORT_FILTER_PREASSIGN, "MAC bridge port filter preassign table", OMCI_ORIGIN_ONU,
		ACTIONS_ONU_RW, FILTER_PREASSIGN_ATTRS, ARR_LEN(FILTER_PREASSIGN_ATTRS),
	},
	{
		OMCI_CLASS_VLAN_TAGGING_FILTER, "VLAN tagging filter data", OMCI_ORIGIN_OLT,
		ACTIONS_OLT_RW, VLAN_FILTER_ATTRS, ARR_LEN(VLAN_FILTER_ATTRS),
	},
	{
		OMCI_CLASS_ETHERNET_PM_HISTORY_DATA_2, "Ethernet PM history data 2", OMCI_ORIGIN_OLT,
		ACTIONS_PM, ETHERNET_PM_2_ATTRS, ARR_LEN(ETHERNET_PM_2_ATTRS),
	},
	{
		OMCI_CLASS_IEEE_8021P_MAPPER, "IEEE 802.1p mapper service profile", OMCI_ORIGIN_OLT,
		ACTIONS_OLT_RW, IEEE_8021P_MAPPER_ATTRS, ARR_LEN(IEEE_8021P_MAPPER_ATTRS),
	},
	{
		OMCI_CLASS_OLT_G, "OLT-G", OMCI_ORIGIN_ONU,
		ACTIONS_ONU_RW, OLT_G_ATTRS, ARR_LEN(OLT_G_ATTRS),
	},
	{
		OMCI_CLASS_ONU_POWER_SHEDDING, "ONU power shedding", OMCI_ORIGIN_ONU,
		ACTIONS_ONU_RW, POWER_SHEDDING_ATTRS, ARR_LEN(POWER_SHEDDING_ATTRS),
	},
	{
		OMCI_CLASS_EXTENDED_VLAN_TAGGING, "Extended VLAN tagging operation configuration data", OMCI_ORIGIN_OLT,
		ACTIONS_OLT_TABLE, EXTENDED_VLAN_ATTRS, ARR_LEN(EXTENDED_VLAN_ATTRS),
	},
	{
		OMCI_CLASS_VENDOR_247, "Vendor class 247", OMCI_ORIGIN_ONU,
		ACTIONS_GET, NULL, 0u,
	},
	{
		OMCI_CLASS_ONU_G, "ONU-G", OMCI_ORIGIN_ONU,
		ACTIONS_ONU_RW | ACT_BIT(OMCI_ACTION_SYNCHRONIZE_TIME),
		ONU_G_ATTRS, ARR_LEN(ONU_G_ATTRS),
	},
	{
		OMCI_CLASS_ONU2_G, "ONU2-G", OMCI_ORIGIN_ONU,
		ACTIONS_ONU_RW, ONU2_G_ATTRS, ARR_LEN(ONU2_G_ATTRS),
	},
	{
		OMCI_CLASS_TCONT, "T-CONT", OMCI_ORIGIN_ONU,
		ACTIONS_ONU_RW, TCONT_ATTRS, ARR_LEN(TCONT_ATTRS),
	},
	{
		OMCI_CLASS_ANI_G, "ANI-G", OMCI_ORIGIN_ONU,
		ACTIONS_ONU_RW, ANI_G_ATTRS, ARR_LEN(ANI_G_ATTRS),
	},
	{
		OMCI_CLASS_UNI_G, "UNI-G", OMCI_ORIGIN_ONU,
		ACTIONS_ONU_RW, UNI_G_ATTRS, ARR_LEN(UNI_G_ATTRS),
	},
	{
		OMCI_CLASS_GEM_INTERWORKING_TP, "GEM interworking termination point", OMCI_ORIGIN_OLT,
		ACTIONS_OLT_RW, GEM_INTERWORKING_ATTRS, ARR_LEN(GEM_INTERWORKING_ATTRS),
	},
	{
		OMCI_CLASS_GEM_PORT_PM_HISTORY_DATA, "GEM port PM history data", OMCI_ORIGIN_OLT,
		ACTIONS_PM, GEM_PORT_PM_ATTRS, ARR_LEN(GEM_PORT_PM_ATTRS),
	},
	{
		OMCI_CLASS_GEM_PORT_NETWORK_CTP, "GEM port network CTP", OMCI_ORIGIN_OLT,
		ACTIONS_OLT_RW, GEM_PORT_ATTRS, ARR_LEN(GEM_PORT_ATTRS),
	},
	{
		OMCI_CLASS_GAL_ETHERNET_PROFILE, "GAL Ethernet profile", OMCI_ORIGIN_OLT,
		ACTIONS_OLT_RW, GAL_PROFILE_ATTRS, ARR_LEN(GAL_PROFILE_ATTRS),
	},
	{
		OMCI_CLASS_THRESHOLD_DATA_1, "Threshold data 1", OMCI_ORIGIN_OLT,
		ACTIONS_OLT_RW, THRESHOLD_ATTRS, ARR_LEN(THRESHOLD_ATTRS),
	},
	{
		OMCI_CLASS_THRESHOLD_DATA_2, "Threshold data 2", OMCI_ORIGIN_OLT,
		ACTIONS_OLT_RW, THRESHOLD_ATTRS, ARR_LEN(THRESHOLD_ATTRS),
	},
	{
		OMCI_CLASS_PRIORITY_QUEUE, "Priority queue", OMCI_ORIGIN_ONU,
		ACTIONS_ONU_RW, PRIORITY_QUEUE_ATTRS, ARR_LEN(PRIORITY_QUEUE_ATTRS),
	},
	{
		OMCI_CLASS_TRAFFIC_SCHEDULER, "Traffic scheduler", OMCI_ORIGIN_ONU,
		ACTIONS_ONU_RW, TRAFFIC_SCHEDULER_ATTRS, ARR_LEN(TRAFFIC_SCHEDULER_ATTRS),
	},
	{
		OMCI_CLASS_TRAFFIC_DESCRIPTOR, "GEM traffic descriptor", OMCI_ORIGIN_OLT,
		ACTIONS_OLT_RW, TRAFFIC_DESCRIPTOR_ATTRS, ARR_LEN(TRAFFIC_DESCRIPTOR_ATTRS),
	},
	{
		OMCI_CLASS_MULTICAST_GEM_INTERWORKING_TP, "Multicast GEM interworking termination point", OMCI_ORIGIN_OLT,
		ACTIONS_OLT_TABLE, MULTICAST_GEM_ATTRS, ARR_LEN(MULTICAST_GEM_ATTRS),
	},
	{
		OMCI_CLASS_OMCI, "OMCI", OMCI_ORIGIN_ONU,
		ACTIONS_GET | ACT_BIT(OMCI_ACTION_GET_NEXT),
		OMCI_ATTRS, ARR_LEN(OMCI_ATTRS),
	},
	{
		OMCI_CLASS_ETHERNET_PM_HISTORY_DATA_3, "Ethernet PM history data 3", OMCI_ORIGIN_OLT,
		ACTIONS_PM, ETHERNET_PM_ATTRS, ARR_LEN(ETHERNET_PM_ATTRS),
	},
	{
		OMCI_CLASS_MULTICAST_OPERATIONS_PROFILE, "Multicast operations profile", OMCI_ORIGIN_OLT,
		ACTIONS_OLT_TABLE, MULTICAST_OPERATIONS_ATTRS, ARR_LEN(MULTICAST_OPERATIONS_ATTRS),
	},
	{
		OMCI_CLASS_MULTICAST_SUBSCRIBER_CONFIG, "Multicast subscriber configuration info", OMCI_ORIGIN_OLT,
		ACTIONS_OLT_RW, MULTICAST_SUBSCRIBER_ATTRS, ARR_LEN(MULTICAST_SUBSCRIBER_ATTRS),
	},
	{
		OMCI_CLASS_MULTICAST_SUBSCRIBER_MONITOR, "Multicast subscriber monitor", OMCI_ORIGIN_OLT,
		ACTIONS_OLT_TABLE, MULTICAST_MONITOR_ATTRS, ARR_LEN(MULTICAST_MONITOR_ATTRS),
	},
	{
		OMCI_CLASS_FEC_PM_HISTORY_DATA, "FEC PM history data", OMCI_ORIGIN_OLT,
		ACTIONS_PM, FEC_PM_ATTRS, ARR_LEN(FEC_PM_ATTRS),
	},
	{
		OMCI_CLASS_VEIP, "Virtual Ethernet interface point", OMCI_ORIGIN_ONU,
		ACTIONS_ONU_RW, VEIP_ATTRS, ARR_LEN(VEIP_ATTRS),
	},
	{
		OMCI_CLASS_ENHANCED_SECURITY_CONTROL, "Enhanced security control", OMCI_ORIGIN_ONU,
		ACTIONS_ONU_RW | ACT_BIT(OMCI_ACTION_GET_NEXT),
		ENHANCED_SECURITY_ATTRS, ARR_LEN(ENHANCED_SECURITY_ATTRS),
	},
	{
		OMCI_CLASS_ETHERNET_FRAME_EXTENDED_PM, "Ethernet frame extended PM", OMCI_ORIGIN_OLT,
		ACTIONS_PM, ETHERNET_FRAME_EXTENDED_PM_ATTRS, ARR_LEN(ETHERNET_FRAME_EXTENDED_PM_ATTRS),
	},
	{
		OMCI_CLASS_VENDOR_351, "Vendor class 351", OMCI_ORIGIN_OLT,
		ACTIONS_PM, VENDOR_351_ATTRS, ARR_LEN(VENDOR_351_ATTRS),
	},
	{
		OMCI_CLASS_VENDOR_65330, "Vendor class 65330", OMCI_ORIGIN_OLT,
		ACTIONS_OLT_RW, VENDOR_65330_ATTRS, ARR_LEN(VENDOR_65330_ATTRS),
	},
	{
		OMCI_CLASS_VENDOR_65346, "Vendor class 65346", OMCI_ORIGIN_OLT,
		ACTIONS_OLT_RW, VENDOR_65346_ATTRS, ARR_LEN(VENDOR_65346_ATTRS),
	},
	{
		OMCI_CLASS_CUC_ONU_CAPABILITY, "CUC ONU capability", OMCI_ORIGIN_ONU,
		ACTIONS_GET, ONU_CAPABILITY_ATTRS, ARR_LEN(ONU_CAPABILITY_ATTRS),
	},
	{
		OMCI_CLASS_ONU_CAPABILITY, "ONU capability", OMCI_ORIGIN_ONU,
		ACTIONS_GET, ONU_CAPABILITY_ATTRS, ARR_LEN(ONU_CAPABILITY_ATTRS),
	},
	{
		OMCI_CLASS_CTC_LOID_AUTH, "CTC LOID authentication", OMCI_ORIGIN_ONU,
		ACTIONS_ONU_RW, CTC_LOID_ATTRS, ARR_LEN(CTC_LOID_ATTRS),
	},
};

const omci_me_def_t *omci_schema_table(size_t *out_count)
{
	if (out_count)
		*out_count = ARR_LEN(MANAGED_ENTITIES);
	return MANAGED_ENTITIES;
}

const omci_me_def_t *omci_schema_find(uint16_t class_id)
{
	size_t lo = 0u;
	size_t hi = ARR_LEN(MANAGED_ENTITIES);

	while (lo < hi) {
		size_t mid = lo + (hi - lo) / 2u;
		uint16_t id = MANAGED_ENTITIES[mid].class_id;

		if (id == class_id)
			return &MANAGED_ENTITIES[mid];
		if (id < class_id)
			lo = mid + 1u;
		else
			hi = mid;
	}
	return NULL;
}

bool omci_schema_supports_action(const omci_me_def_t *def, uint8_t action)
{
	if (!def || action >= 32u)
		return false;
	return (def->actions & ACT_BIT(action)) != 0u;
}
