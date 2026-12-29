/* SPDX-License-Identifier: GPL-2.0-only */
#include "omci_internal.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pon/buf.h"

#define ALLOC_ID_RECHECK_INTERVAL_MS 1000

static uint16_t read_be16_val(const uint8_t *p)
{
	return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t read_be32_val(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static const omci_attr_t *get_attr(const omci_entity_t *ent, uint8_t index)
{
	if (!ent || index < 1u || index > OMCI_MAX_ATTRS)
		return NULL;
	if (!ent->attrs[index - 1u].present)
		return NULL;
	return &ent->attrs[index - 1u];
}

static bool get_attr_u16(const omci_entity_t *ent, uint8_t index, uint16_t *out)
{
	const omci_attr_t *a = get_attr(ent, index);

	if (!a || a->is_table || a->len < 2u)
		return false;
	*out = read_be16_val(a->value);
	return true;
}

static bool get_attr_u8(const omci_entity_t *ent, uint8_t index, uint8_t *out)
{
	const omci_attr_t *a = get_attr(ent, index);

	if (!a || a->is_table || a->len < 1u)
		return false;
	*out = a->value[0];
	return true;
}

static void omci_text_copy(const omci_attr_t *a, char *out, size_t cap)
{
	size_t end;

	if (!out || cap == 0u)
		return;
	out[0] = '\0';
	if (!a || a->is_table)
		return;
	end = 0u;
	while (end < a->len && a->value[end] != 0u && a->value[end] != 0xffu)
		end++;
	while (end > 0u && (a->value[end - 1u] == ' ' || a->value[end - 1u] == '\t' ||
			    a->value[end - 1u] == '\r' || a->value[end - 1u] == '\n'))
		end--;
	if (end >= cap)
		end = cap - 1u;
	if (end > 0u)
		memcpy(out, a->value, end);
	out[end] = '\0';
}

static void insert_u16_sorted(uint16_t *arr, size_t *count, size_t cap, uint16_t v)
{
	size_t i, pos = *count;

	for (i = 0u; i < *count; i++) {
		if (arr[i] == v)
			return;
		if (arr[i] > v) {
			pos = i;
			break;
		}
	}
	if (*count >= cap)
		return;
	if (pos < *count)
		memmove(&arr[pos + 1u], &arr[pos], (*count - pos) * sizeof(arr[0]));
	arr[pos] = v;
	(*count)++;
}

static void insert_u8_sorted(uint8_t *arr, size_t *count, size_t cap, uint8_t v)
{
	size_t i, pos = *count;

	for (i = 0u; i < *count; i++) {
		if (arr[i] == v)
			return;
		if (arr[i] > v) {
			pos = i;
			break;
		}
	}
	if (*count >= cap)
		return;
	if (pos < *count)
		memmove(&arr[pos + 1u], &arr[pos], (*count - pos) * sizeof(arr[0]));
	arr[pos] = v;
	(*count)++;
}

static void collect_extended_vlan_ids(const uint8_t *row, size_t row_len,
				      uint16_t *out, size_t *count, size_t cap)
{
	size_t i;

	if (row_len != 16u)
		return;
	for (i = 0u; i < 4u; i++) {
		size_t off = i * 4u;
		uint32_t word = read_be32_val(&row[off]);
		/* Filter fields place VID in bits 27..15; treatment fields use bits 15..3. */
		uint16_t vid = (off < 8u)
			? (uint16_t)((word >> 15) & 0x1fffu)
			: (uint16_t)((word >> 3) & 0x1fffu);

		if (vid >= 1u && vid <= 4094u)
			insert_u16_sorted(out, count, cap, vid);
	}
}

static void collect_multicast_acl_vlan_id(const uint8_t *row, size_t row_len,
					  uint16_t *out, size_t *count, size_t cap)
{
	uint16_t vlan_id;

	if (row_len != 24u)
		return;
	vlan_id = (uint16_t)(read_be16_val(&row[4]) & 0x0fffu);
	if (vlan_id >= 1u && vlan_id <= 4094u)
		insert_u16_sorted(out, count, cap, vlan_id);
}

static int dp_cmp(const void *pa, const void *pb)
{
	const pon_datapath_entry_t *a = pa;
	const pon_datapath_entry_t *b = pb;

	if (a->multicast != b->multicast)
		return a->multicast ? 1 : -1;
	if (a->vlan_id != b->vlan_id)
		return (a->vlan_id < b->vlan_id) ? -1 : 1;
	if (a->alloc_id != b->alloc_id)
		return (a->alloc_id < b->alloc_id) ? -1 : 1;
	if (a->gem_id != b->gem_id)
		return (a->gem_id < b->gem_id) ? -1 : 1;
	if (a->pbit_mask != b->pbit_mask)
		return (a->pbit_mask < b->pbit_mask) ? -1 : 1;
	return 0;
}

static bool dp_equal(const pon_datapath_entry_t *a, const pon_datapath_entry_t *b)
{
	return a->alloc_id == b->alloc_id &&
	       a->gem_id == b->gem_id &&
	       a->vlan_id == b->vlan_id &&
	       a->pbit_mask == b->pbit_mask &&
	       a->multicast == b->multicast;
}

static void dp_push(pon_datapath_spec_t *spec, const pon_datapath_entry_t *entry)
{
	if (spec->count < PON_MAX_DATAPATHS)
		spec->entries[spec->count++] = *entry;
}

static void dp_sort_dedup(pon_datapath_spec_t *spec)
{
	size_t i, out = 0u;

	if (spec->count <= 1u)
		return;
	qsort(spec->entries, spec->count, sizeof(spec->entries[0]), dp_cmp);
	for (i = 0u; i < spec->count; i++) {
		if (out == 0u || !dp_equal(&spec->entries[out - 1u], &spec->entries[i]))
			spec->entries[out++] = spec->entries[i];
	}
	spec->count = out;
}

typedef struct {
	uint16_t entity_id;
	uint16_t value;
} u16_map_t;

typedef struct {
	uint16_t entity_id;
	pon_datapath_entry_t entry;
} dp_map_t;

typedef struct {
	uint16_t mapper_id;
	uint16_t gem_id;
	pon_datapath_entry_t entry;
} mapper_map_t;

static bool lookup_u16(const u16_map_t *arr, size_t count, uint16_t key, uint16_t *out)
{
	size_t i;

	for (i = 0u; i < count; i++) {
		if (arr[i].entity_id == key) {
			*out = arr[i].value;
			return true;
		}
	}
	return false;
}

static const pon_datapath_entry_t *lookup_dp(const dp_map_t *arr, size_t count, uint16_t key)
{
	size_t i;

	for (i = 0u; i < count; i++) {
		if (arr[i].entity_id == key)
			return &arr[i].entry;
	}
	return NULL;
}

void omci_prov_build_snapshot(const omci_mib_t *mib, omci_prov_snapshot_t *out)
{
	u16_map_t tcont_alloc[OMCI_MAX_ENTITIES];
	size_t tcont_count = 0u;
	u16_map_t gem_id_by_ent[PON_MAX_DATAPATHS * 2u];
	size_t gem_id_count = 0u;
	dp_map_t unicast_by_ent[PON_MAX_DATAPATHS * 2u];
	size_t unicast_count = 0u;
	dp_map_t mcast_by_iwtp[PON_MAX_DATAPATHS];
	size_t mcast_count = 0u;
	mapper_map_t mapper_paths[PON_MAX_DATAPATHS * 2u];
	size_t mapper_count = 0u;
	const omci_entity_t *olt;
	const omci_entity_t *sec;
	size_t i;

	memset(out, 0, sizeof(*out));
	if (!mib || !mib->entities)
		return;

	olt = omci_mib_find_const(mib, OMCI_CLASS_OLT_G, 0u);
	if (olt) {
		omci_text_copy(get_attr(olt, 1u), out->olt_vendor_id, sizeof(out->olt_vendor_id));
		omci_text_copy(get_attr(olt, 2u), out->olt_equipment_id, sizeof(out->olt_equipment_id));
		omci_text_copy(get_attr(olt, 3u), out->olt_version, sizeof(out->olt_version));
	}

	sec = omci_mib_find_const(mib, OMCI_CLASS_ENHANCED_SECURITY_CONTROL, 0u);
	if (sec) {
		const omci_attr_t *tbl = get_attr(sec, 11u);

		out->enhanced_security = true;
		if (tbl && tbl->is_table) {
			for (i = 0u; i < tbl->row_count; i++) {
				/* Row identifier bits 7..6 carry key index; bits 3..0 fragment number. */
				insert_u8_sorted(out->broadcast_key_indexes,
						 &out->broadcast_key_index_count,
						 OMCI_MAX_BCAST_KEYS,
						 (uint8_t)(tbl->rows[i].key[0] >> 6));
			}
		}
	}

	/* Collect T-CONTs */
	for (i = 0u; i < mib->entity_count; i++) {
		const omci_entity_t *ent = &mib->entities[i];
		uint16_t alloc;

		if (ent->class_id != OMCI_CLASS_TCONT)
			continue;
		if (get_attr_u16(ent, 1u, &alloc) && alloc != 0xffffu) {
			tcont_alloc[tcont_count].entity_id = ent->entity_id;
			tcont_alloc[tcont_count].value = alloc;
			tcont_count++;
		}
	}
	out->configured_tconts = tcont_count;

	/* Collect GEM Port Network CTPs */
	for (i = 0u; i < mib->entity_count; i++) {
		const omci_entity_t *ent = &mib->entities[i];
		uint16_t gem_id, tcont, alloc_id;
		uint8_t dir;

		if (ent->class_id != OMCI_CLASS_GEM_PORT_NETWORK_CTP)
			continue;
		if (!get_attr_u16(ent, 1u, &gem_id))
			continue;
		if (gem_id_count < sizeof(gem_id_by_ent) / sizeof(gem_id_by_ent[0])) {
			gem_id_by_ent[gem_id_count].entity_id = ent->entity_id;
			gem_id_by_ent[gem_id_count].value = gem_id;
			gem_id_count++;
		}
		if (get_attr_u16(ent, 2u, &tcont) && get_attr_u8(ent, 3u, &dir) &&
		    dir == 3u && lookup_u16(tcont_alloc, tcont_count, tcont, &alloc_id)) {
			if (unicast_count < sizeof(unicast_by_ent) / sizeof(unicast_by_ent[0])) {
				unicast_by_ent[unicast_count].entity_id = ent->entity_id;
				unicast_by_ent[unicast_count].entry.alloc_id = alloc_id;
				unicast_by_ent[unicast_count].entry.gem_id = gem_id;
				unicast_by_ent[unicast_count].entry.vlan_id = PON_VLAN_ANY;
				unicast_by_ent[unicast_count].entry.pbit_mask = 0u;
				unicast_by_ent[unicast_count].entry.multicast = false;
				unicast_count++;
			}
		}
	}

	/* Collect Multicast GEM IWTPs (Class 281) */
	for (i = 0u; i < mib->entity_count; i++) {
		const omci_entity_t *ent = &mib->entities[i];
		uint16_t ctp_ent, gem_id;

		if (ent->class_id != OMCI_CLASS_MULTICAST_GEM_INTERWORKING_TP)
			continue;
		if (!get_attr_u16(ent, 1u, &ctp_ent))
			continue;
		if (!lookup_u16(gem_id_by_ent, gem_id_count, ctp_ent, &gem_id))
			continue;
		if (mcast_count < PON_MAX_DATAPATHS) {
			mcast_by_iwtp[mcast_count].entity_id = ent->entity_id;
			mcast_by_iwtp[mcast_count].entry.alloc_id = PON_ALLOC_ID_MULTICAST;
			mcast_by_iwtp[mcast_count].entry.gem_id = gem_id;
			mcast_by_iwtp[mcast_count].entry.vlan_id = PON_VLAN_ANY;
			mcast_by_iwtp[mcast_count].entry.pbit_mask = 0xffu;
			mcast_by_iwtp[mcast_count].entry.multicast = true;
			mcast_count++;
		}
	}

	/* Resolve IEEE 802.1p mapper p-bit masks (Class 130) */
	for (i = 0u; i < mib->entity_count; i++) {
		const omci_entity_t *ent = &mib->entities[i];
		uint8_t pbit;

		if (ent->class_id != OMCI_CLASS_IEEE_8021P_MAPPER)
			continue;
		for (pbit = 0u; pbit < 8u; pbit++) {
			uint16_t ptr, ctp_ent;
			const omci_entity_t *iwtp;
			const pon_datapath_entry_t *base;
			size_t m;
			bool found = false;

			if (!get_attr_u16(ent, (uint8_t)(pbit + 2u), &ptr) || ptr == 0xffffu)
				continue;
			iwtp = omci_mib_find_const(mib, OMCI_CLASS_GEM_INTERWORKING_TP, ptr);
			if (!iwtp || !get_attr_u16(iwtp, 1u, &ctp_ent))
				ctp_ent = ptr;
			base = lookup_dp(unicast_by_ent, unicast_count, ctp_ent);
			if (!base)
				continue;
			for (m = 0u; m < mapper_count; m++) {
				if (mapper_paths[m].mapper_id == ent->entity_id &&
				    mapper_paths[m].gem_id == base->gem_id) {
					mapper_paths[m].entry.pbit_mask |= (uint8_t)(1u << pbit);
					found = true;
					break;
				}
			}
			if (!found && mapper_count < sizeof(mapper_paths) / sizeof(mapper_paths[0])) {
				mapper_paths[mapper_count].mapper_id = ent->entity_id;
				mapper_paths[mapper_count].gem_id = base->gem_id;
				mapper_paths[mapper_count].entry = *base;
				mapper_paths[mapper_count].entry.pbit_mask = (uint8_t)(1u << pbit);
				mapper_count++;
			}
		}
	}

	/* Resolve MAC Bridge Port Config Data (Class 47) + VLAN Tagging Filter (Class 84) */
	for (i = 0u; i < mib->entity_count; i++) {
		const omci_entity_t *bridge = &mib->entities[i];
		pon_datapath_entry_t paths[PON_MAX_DATAPATHS];
		size_t path_count = 0u;
		uint8_t tp_type;
		uint16_t ptr;
		const omci_entity_t *filter;
		size_t j;

		if (bridge->class_id != OMCI_CLASS_MAC_BRIDGE_PORT_CONFIG_DATA)
			continue;
		if (!get_attr_u8(bridge, 3u, &tp_type) || !get_attr_u16(bridge, 4u, &ptr))
			continue;

		if (tp_type == 3u) {
			for (j = 0u; j < mapper_count; j++) {
				if (mapper_paths[j].mapper_id == ptr &&
				    path_count < PON_MAX_DATAPATHS)
					paths[path_count++] = mapper_paths[j].entry;
			}
		} else if (tp_type == 5u) {
			const omci_entity_t *iwtp =
				omci_mib_find_const(mib, OMCI_CLASS_GEM_INTERWORKING_TP, ptr);
			uint16_t ctp_ent;
			const pon_datapath_entry_t *p;

			if (iwtp && get_attr_u16(iwtp, 1u, &ctp_ent)) {
				p = lookup_dp(unicast_by_ent, unicast_count, ctp_ent);
				if (p)
					paths[path_count++] = *p;
			}
		} else if (tp_type == 6u) {
			const pon_datapath_entry_t *p = lookup_dp(mcast_by_iwtp, mcast_count, ptr);

			if (p)
				paths[path_count++] = *p;
		}
		if (path_count == 0u)
			continue;

		filter = omci_mib_find_const(mib, OMCI_CLASS_VLAN_TAGGING_FILTER, bridge->entity_id);
		if (!filter) {
			for (j = 0u; j < path_count; j++)
				dp_push(&out->data_paths, &paths[j]);
			continue;
		}

		{
			uint8_t op = 0u, cnt = 0u;
			const omci_attr_t *list = get_attr(filter, 1u);
			size_t before = out->data_paths.count;
			size_t k;

			(void)get_attr_u8(filter, 2u, &op);
			(void)get_attr_u8(filter, 3u, &cnt);
			if (cnt > 12u)
				cnt = 12u;
			if (!list || list->is_table || list->len < 2u) {
				for (j = 0u; j < path_count; j++)
					dp_push(&out->data_paths, &paths[j]);
				continue;
			}
			for (k = 0u; k < cnt && (k * 2u + 2u) <= list->len; k++) {
				uint16_t tci = read_be16_val(&list->value[k * 2u]);

				if (op == 0x03u || op == 0x04u || op == 0x0fu ||
				    op == 0x10u || op == 0x16u) {
					uint16_t vid = (uint16_t)(tci & 0x0fffu);

					if (vid < 1u || vid > 4094u)
						continue;
					for (j = 0u; j < path_count; j++) {
						pon_datapath_entry_t e = paths[j];

						e.vlan_id = vid;
						if (e.pbit_mask == 0u)
							e.pbit_mask = 0xffu;
						dp_push(&out->data_paths, &e);
					}
				} else if (op == 0x07u || op == 0x08u || op == 0x11u || op == 0x12u) {
					uint8_t pbit = (uint8_t)((tci >> 13) & 7u);
					uint8_t pbit_bit = (uint8_t)(1u << pbit);

					for (j = 0u; j < path_count; j++) {
						if (paths[j].pbit_mask == 0u ||
						    (paths[j].pbit_mask & pbit_bit) != 0u) {
							pon_datapath_entry_t e = paths[j];

							e.pbit_mask = pbit_bit;
							dp_push(&out->data_paths, &e);
						}
					}
				}
			}
			if (out->data_paths.count == before) {
				for (j = 0u; j < path_count; j++)
					dp_push(&out->data_paths, &paths[j]);
			}
		}
	}

	/* Fallback to mapper paths if no unicast bridge paths resolved */
	{
		bool has_unicast = false;

		for (i = 0u; i < out->data_paths.count; i++) {
			if (!out->data_paths.entries[i].multicast) {
				has_unicast = true;
				break;
			}
		}
		if (!has_unicast) {
			for (i = 0u; i < mapper_count; i++)
				dp_push(&out->data_paths, &mapper_paths[i].entry);
		}
	}

	/* Include Class 281 downstream multicast GEMs not already attached to a bridge path */
	for (i = 0u; i < mcast_count; i++) {
		bool exists = false;
		size_t j;

		for (j = 0u; j < out->data_paths.count; j++) {
			if (out->data_paths.entries[j].multicast &&
			    out->data_paths.entries[j].gem_id == mcast_by_iwtp[i].entry.gem_id) {
				exists = true;
				break;
			}
		}
		if (!exists)
			dp_push(&out->data_paths, &mcast_by_iwtp[i].entry);
	}

	/* Count entities & collect Extended VLAN / VLAN filter rules */
	for (i = 0u; i < mib->entity_count; i++) {
		const omci_entity_t *ent = &mib->entities[i];

		switch (ent->class_id) {
		case OMCI_CLASS_GEM_PORT_NETWORK_CTP:
			out->gem_ports++;
			break;
		case OMCI_CLASS_GEM_INTERWORKING_TP:
		case OMCI_CLASS_MULTICAST_GEM_INTERWORKING_TP:
			out->gem_interworking_tps++;
			break;
		case OMCI_CLASS_EXTENDED_VLAN_TAGGING: {
			const omci_attr_t *tbl = get_attr(ent, 6u);

			if (tbl && tbl->is_table) {
				size_t r;

				out->vlan_rules += tbl->row_count;
				for (r = 0u; r < tbl->row_count; r++) {
					collect_extended_vlan_ids(tbl->rows[r].val,
								  tbl->rows[r].val_len,
								  out->vlan_ids,
								  &out->vlan_id_count,
								  OMCI_MAX_VLANS);
				}
			}
			break;
		}
		case OMCI_CLASS_VLAN_TAGGING_FILTER: {
			uint8_t cnt = 0u;

			(void)get_attr_u8(ent, 3u, &cnt);
			if (cnt > 12u)
				cnt = 12u;
			out->vlan_rules += cnt;
			break;
		}
		default:
			break;
		}
	}

	dp_sort_dedup(&out->data_paths);

	for (i = 0u; i < out->data_paths.count; i++) {
		uint16_t vid = out->data_paths.entries[i].vlan_id;

		if (vid < 1u || vid > 4094u)
			continue;
		if (out->data_paths.entries[i].multicast) {
			insert_u16_sorted(out->multicast_vlan_ids,
					  &out->multicast_vlan_id_count,
					  OMCI_MAX_VLANS, vid);
		} else {
			insert_u16_sorted(out->vlan_ids,
					  &out->vlan_id_count,
					  OMCI_MAX_VLANS, vid);
		}
	}

	/* Class 310 -> Class 309 IGMP upstream & multicast ACL VLANs */
	for (i = 0u; i < mib->entity_count; i++) {
		const omci_entity_t *sub = &mib->entities[i];
		const omci_entity_t *prof;
		uint16_t prof_id, tci, vid;
		uint8_t tag_ctrl;
		size_t idx_i;

		if (sub->class_id != OMCI_CLASS_MULTICAST_SUBSCRIBER_CONFIG)
			continue;
		if (!get_attr_u16(sub, 2u, &prof_id))
			continue;
		prof = omci_mib_find_const(mib, OMCI_CLASS_MULTICAST_OPERATIONS_PROFILE, prof_id);
		if (!prof)
			continue;
		for (idx_i = 0u; idx_i < 2u; idx_i++) {
			const omci_attr_t *tbl = get_attr(prof, (idx_i == 0u) ? 7u : 8u);
			size_t r;

			if (!tbl || !tbl->is_table)
				continue;
			for (r = 0u; r < tbl->row_count; r++) {
				collect_multicast_acl_vlan_id(tbl->rows[r].val,
							      tbl->rows[r].val_len,
							      out->multicast_vlan_ids,
							      &out->multicast_vlan_id_count,
							      OMCI_MAX_VLANS);
			}
		}
		if (!get_attr_u8(prof, 5u, &tag_ctrl) || tag_ctrl > 3u)
			continue;
		insert_u8_sorted(out->igmp_upstream_tag_controls,
				 &out->igmp_upstream_tag_control_count,
				 4u, tag_ctrl);
		if (tag_ctrl == 0u)
			continue;
		if (!get_attr_u16(prof, 4u, &tci))
			continue;
		vid = (uint16_t)(tci & 0x0fffu);
		if (vid >= 1u && vid <= 4094u) {
			insert_u16_sorted(out->igmp_upstream_vlan_ids,
					  &out->igmp_upstream_vlan_id_count,
					  OMCI_MAX_VLANS, vid);
		}
	}
}

static void publish_service_ready(const omci_backend_t *be, bool ready)
{
	if (be->hal && be->hal->set_service_ready && be->hal_ctx)
		(void)be->hal->set_service_ready(be->hal_ctx, ready);
}

static void set_active_from_spec(omci_backend_t *be)
{
	size_t i;

	be->has_active_alloc_id = false;
	be->has_active_gem_id = false;
	for (i = 0u; i < be->applied.count; i++) {
		if (!be->applied.entries[i].multicast) {
			be->has_active_alloc_id = true;
			be->active_alloc_id = be->applied.entries[i].alloc_id;
			be->has_active_gem_id = true;
			be->active_gem_id = be->applied.entries[i].gem_id;
			break;
		}
	}
}

static bool spec_equal(const pon_datapath_spec_t *a, const pon_datapath_spec_t *b)
{
	size_t i;

	if (a->count != b->count)
		return false;
	for (i = 0u; i < a->count; i++) {
		if (!dp_equal(&a->entries[i], &b->entries[i]))
			return false;
	}
	return true;
}

static int clear_applied(omci_backend_t *be)
{
	if (be->applied.count == 0u)
		return 0;
	if (be->hal && be->hal->clear_datapath && be->hal_ctx) {
		int rc = be->hal->clear_datapath(be->hal_ctx);

		if (rc != 0)
			return rc;
	}
	be->applied.count = 0u;
	be->has_active_alloc_id = false;
	be->has_active_gem_id = false;
	return 0;
}

static void set_error(omci_backend_t *be, const char *msg)
{
	be->has_error = true;
	snprintf(be->error, sizeof(be->error), "%s", msg);
}

void omci_backend_init(omci_backend_t *be, const pon_hal_ops_t *hal,
		       pon_hal_ctx_t *hal_ctx, uint32_t alloc_id_timeout_s)
{
	bool configured = false;
	uint32_t pending = 0u;

	memset(be, 0, sizeof(*be));
	be->hal = hal;
	be->hal_ctx = hal_ctx;
	be->alloc_id_timeout_s = alloc_id_timeout_s;
	be->state = "waiting-for-gem";

	if (hal && hal->read_datapath && hal_ctx) {
		if (hal->read_datapath(hal_ctx, &be->applied, &configured, &pending) == 0 &&
		    configured) {
			set_active_from_spec(be);
			if (be->has_active_alloc_id)
				be->state = "kernel-mapping-present";
		} else {
			be->applied.count = 0u;
		}
	}
}

void omci_backend_reconcile(omci_backend_t *be, const omci_prov_snapshot_t *snap)
{
	bool was_waiting = be->waiting;
	uint64_t waiting_since = be->waiting_since_ms;
	bool configured = false;
	uint32_t pending = 0u;
	pon_datapath_spec_t desired;
	uint16_t distinct_gems[PON_MAX_DATAPATHS];
	size_t distinct_count = 0u;
	bool service_ready = false;
	size_t i;

	be->has_error = false;
	be->error[0] = '\0';
	be->waiting = false;

	/* Re-read active hardware mappings (new PON epoch may clear them). */
	if (be->hal && be->hal->read_datapath && be->hal_ctx) {
		int rc = be->hal->read_datapath(be->hal_ctx, &be->applied, &configured, &pending);

		if (rc != 0) {
			publish_service_ready(be, false);
			be->state = "apply-failed";
			set_error(be, strerror(-rc > 0 ? -rc : EIO));
			return;
		}
		if (!configured)
			be->applied.count = 0u;
	}
	set_active_from_spec(be);

	desired = snap->data_paths;
	for (i = 0u; i < desired.count; i++) {
		if (!desired.entries[i].multicast) {
			insert_u16_sorted(distinct_gems, &distinct_count,
					  PON_MAX_DATAPATHS, desired.entries[i].gem_id);
		}
	}

	if (distinct_count == 1u) {
		/* A single upstream GEM accepts every VLAN and keeps multicast GEMs separate. */
		pon_datapath_entry_t unicast;
		pon_datapath_spec_t promoted;
		bool got_unicast = false;

		memset(&promoted, 0, sizeof(promoted));
		memset(&unicast, 0, sizeof(unicast));
		for (i = 0u; i < desired.count; i++) {
			if (!desired.entries[i].multicast && !got_unicast) {
				unicast = desired.entries[i];
				unicast.vlan_id = PON_VLAN_ANY;
				unicast.pbit_mask = 0xffu;
				promoted.entries[promoted.count++] = unicast;
				got_unicast = true;
			}
		}
		for (i = 0u; i < desired.count; i++) {
			if (desired.entries[i].multicast && promoted.count < PON_MAX_DATAPATHS)
				promoted.entries[promoted.count++] = desired.entries[i];
		}
		desired = promoted;
	} else if (distinct_count > 1u) {
		for (i = 0u; i < desired.count; i++) {
			const pon_datapath_entry_t *p = &desired.entries[i];
			bool conflict = false;
			size_t j;

			if (p->multicast)
				continue;
			for (j = 0u; j < i; j++) {
				const pon_datapath_entry_t *o = &desired.entries[j];

				if (!o->multicast && (p->pbit_mask & o->pbit_mask) != 0u &&
				    p->vlan_id == o->vlan_id) {
					conflict = true;
					break;
				}
			}
			if (p->pbit_mask == 0u || conflict) {
				int crc = clear_applied(be);

				publish_service_ready(be, false);
				if (crc != 0) {
					be->state = "clear-failed";
					set_error(be, strerror(-crc > 0 ? -crc : EIO));
					return;
				}
				be->state = "ambiguous-gem-mapping";
				be->has_error = true;
				snprintf(be->error, sizeof(be->error),
					 "%zu bidirectional GEM paths contain overlapping VLAN/802.1p rules",
					 distinct_count);
				return;
			}
		}
	}

	for (i = 0u; i < desired.count; i++) {
		if (!desired.entries[i].multicast) {
			service_ready = true;
			break;
		}
	}

	if (desired.count == 0u) {
		int crc = clear_applied(be);

		publish_service_ready(be, false);
		if (crc != 0) {
			be->state = "clear-failed";
			set_error(be, strerror(-crc > 0 ? -crc : EIO));
			return;
		}
		be->state = "waiting-for-gem";
		return;
	}

	if (spec_equal(&be->applied, &desired)) {
		be->state = "applied";
		publish_service_ready(be, service_ready);
		return;
	}

	if (be->hal && be->hal->apply_datapath && be->hal_ctx) {
		int rc = be->hal->apply_datapath(be->hal_ctx, &desired);

		if (rc == 0) {
			be->applied = desired;
			be->state = "applied";
			set_active_from_spec(be);
			publish_service_ready(be, service_ready);
		} else if (rc == -EAGAIN) {
			uint64_t now = pon_now_ms();
			uint64_t since = was_waiting ? waiting_since : now;

			publish_service_ready(be, false);
			be->waiting = true;
			be->waiting_since_ms = since;
			if (be->alloc_id_timeout_s > 0u &&
			    now >= since &&
			    (now - since) >= ((uint64_t)be->alloc_id_timeout_s * 1000u)) {
				be->state = "alloc-id-timeout";
				be->has_error = true;
				snprintf(be->error, sizeof(be->error),
					 "PLOAM has not assigned every Alloc-ID after %u s",
					 be->alloc_id_timeout_s);
			} else {
				be->state = "waiting-for-alloc-id";
			}
		} else {
			publish_service_ready(be, false);
			be->state = "apply-failed";
			set_error(be, strerror(-rc > 0 ? -rc : EIO));
		}
	} else {
		be->applied = desired;
		be->state = "applied";
		set_active_from_spec(be);
	}
}

int omci_backend_next_timeout_ms(const omci_backend_t *be)
{
	if (!be || !be->waiting)
		return -1;
	return ALLOC_ID_RECHECK_INTERVAL_MS;
}

bool omci_backend_all_vlans(const omci_backend_t *be)
{
	bool has_unicast = false;
	size_t i;

	if (!be)
		return false;
	for (i = 0u; i < be->applied.count; i++) {
		if (be->applied.entries[i].multicast)
			continue;
		has_unicast = true;
		if (be->applied.entries[i].vlan_id != PON_VLAN_ANY)
			return false;
	}
	return has_unicast;
}

static bool is_graph_class(uint16_t cid)
{
	switch (cid) {
	case OMCI_CLASS_MAC_BRIDGE_PORT_CONFIG_DATA:
	case OMCI_CLASS_VLAN_TAGGING_FILTER:
	case OMCI_CLASS_IEEE_8021P_MAPPER:
	case OMCI_CLASS_EXTENDED_VLAN_TAGGING:
	case OMCI_CLASS_GEM_INTERWORKING_TP:
	case OMCI_CLASS_MULTICAST_GEM_INTERWORKING_TP:
	case OMCI_CLASS_MULTICAST_OPERATIONS_PROFILE:
	case OMCI_CLASS_MULTICAST_SUBSCRIBER_CONFIG:
	case OMCI_CLASS_GEM_PORT_NETWORK_CTP:
	case OMCI_CLASS_TRAFFIC_DESCRIPTOR:
		return true;
	default:
		return false;
	}
}

static const char *graph_class_name(uint16_t cid)
{
	switch (cid) {
	case 47u:  return "MAC Bridge Port Configuration Data";
	case 84u:  return "VLAN Tagging Filter Data";
	case 130u: return "IEEE 802.1p Mapper Service Profile";
	case 171u: return "Extended VLAN Tagging Operation Configuration Data";
	case 266u: return "GEM Interworking Termination Point";
	case 268u: return "GEM Port Network CTP";
	case 280u: return "Traffic Descriptor";
	case 281u: return "Multicast GEM Interworking Termination Point";
	case 309u: return "Multicast Operations Profile";
	case 310u: return "Multicast Subscriber Configuration Info";
	default:   return "Unknown";
	}
}

static void append_fmt(char *buf, size_t cap, size_t *pos, const char *fmt, ...)
	__attribute__((format(printf, 4, 5)));

static void append_fmt(char *buf, size_t cap, size_t *pos, const char *fmt, ...)
{
	va_list ap;
	int n;

	if (*pos >= cap)
		return;
	va_start(ap, fmt);
	n = vsnprintf(buf + *pos, cap - *pos, fmt, ap);
	va_end(ap);
	if (n < 0)
		return;
	if ((size_t)n >= cap - *pos)
		*pos = cap - 1u;
	else
		*pos += (size_t)n;
}

static void append_json_str(char *buf, size_t cap, size_t *pos, const char *s)
{
	const unsigned char *p = (const unsigned char *)(s ? s : "");

	append_fmt(buf, cap, pos, "\"");
	while (*p && *pos + 6u < cap) {
		unsigned char c = *p++;

		if (c == '"')
			append_fmt(buf, cap, pos, "\\\"");
		else if (c == '\\')
			append_fmt(buf, cap, pos, "\\\\");
		else if (c == '\n')
			append_fmt(buf, cap, pos, "\\n");
		else if (c == '\r')
			append_fmt(buf, cap, pos, "\\r");
		else if (c == '\t')
			append_fmt(buf, cap, pos, "\\t");
		else if (c < 0x20u)
			append_fmt(buf, cap, pos, "\\u%04x", c);
		else {
			buf[(*pos)++] = (char)c;
			buf[*pos] = '\0';
		}
	}
	append_fmt(buf, cap, pos, "\"");
}

int omci_prov_format_datapath_json(const omci_mib_t *mib, const omci_prov_snapshot_t *snap,
				   const omci_backend_t *be, char *buf, size_t cap)
{
	size_t pos = 0u;
	size_t i;
	bool first_ent = true;

	if (!buf || cap == 0u)
		return -EINVAL;
	buf[0] = '\0';

	append_fmt(buf, cap, &pos, "{\"protocol_version\":1,\"backend_state\":");
	append_json_str(buf, cap, &pos, be->state ? be->state : "waiting-for-gem");
	append_fmt(buf, cap, &pos, ",\"backend_error\":");
	if (be->has_error)
		append_json_str(buf, cap, &pos, be->error);
	else
		append_fmt(buf, cap, &pos, "null");
	append_fmt(buf, cap, &pos, ",\"data_path_all_vlans\":%s,\"candidates\":[",
		   omci_backend_all_vlans(be) ? "true" : "false");

	for (i = 0u; i < snap->data_paths.count; i++) {
		const pon_datapath_entry_t *c = &snap->data_paths.entries[i];

		append_fmt(buf, cap, &pos,
			   "%s{\"alloc_id\":%u,\"gem_id\":%u,\"vlan_id\":%u,\"pbit_mask\":%u,\"multicast\":%s}",
			   (i == 0u) ? "" : ",",
			   c->alloc_id, c->gem_id, c->vlan_id, c->pbit_mask,
			   c->multicast ? "true" : "false");
	}
	append_fmt(buf, cap, &pos, "],\"entities\":[");

	for (i = 0u; i < mib->entity_count; i++) {
		const omci_entity_t *ent = &mib->entities[i];
		bool first_attr = true;
		uint8_t idx;

		if (!is_graph_class(ent->class_id))
			continue;
		append_fmt(buf, cap, &pos, "%s{\"class_id\":%u,\"class_name\":",
			   first_ent ? "" : ",", ent->class_id);
		first_ent = false;
		append_json_str(buf, cap, &pos, graph_class_name(ent->class_id));
		append_fmt(buf, cap, &pos, ",\"entity_id\":%u,\"attributes\":[", ent->entity_id);

		for (idx = 1u; idx <= 16u; idx++) {
			const omci_attr_t *a = get_attr(ent, idx);
			char hex[(OMCI_MAX_SCALAR_LEN * 2u) + 1u];
			size_t r;

			if (!a)
				continue;
			if (!a->is_table)
				pon_hex_encode(a->value, a->len, hex);
			else
				hex[0] = '\0';
			append_fmt(buf, cap, &pos, "%s{\"index\":%u,\"value\":\"%s\",\"table_rows\":[",
				   first_attr ? "" : ",", idx, hex);
			first_attr = false;
			if (a->is_table) {
				for (r = 0u; r < a->row_count; r++) {
					char khex[(OMCI_MAX_TABLE_KEY_LEN * 2u) + 1u];
					char vhex[(OMCI_MAX_TABLE_ROW_LEN * 2u) + 1u];

					pon_hex_encode(a->rows[r].key, a->rows[r].key_len, khex);
					pon_hex_encode(a->rows[r].val, a->rows[r].val_len, vhex);
					append_fmt(buf, cap, &pos,
						   "%s{\"key\":\"%s\",\"value\":\"%s\"}",
						   (r == 0u) ? "" : ",", khex, vhex);
				}
			}
			append_fmt(buf, cap, &pos, "]}");
		}
		append_fmt(buf, cap, &pos, "]}");
	}
	append_fmt(buf, cap, &pos, "]}\n");
	return 0;
}
