/* SPDX-License-Identifier: GPL-2.0-only */
#include "omci_internal.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "pon/buf.h"
#include "pon/crypto_cmac.h"

#define OMCI_TCONT_COUNT           16u
#define OMCI_TCONT_FIRST_ENTITY    0x8000u
#define OMCI_ETHERNET_UNI_COUNT    4u
#define OMCI_QUEUES_PER_TCONT      8u
#define OMCI_QUEUES_PER_UNI        8u
#define OMCI_US_PQ_COUNT           (OMCI_TCONT_COUNT * OMCI_QUEUES_PER_TCONT)
#define OMCI_DS_PQ_COUNT           (OMCI_ETHERNET_UNI_COUNT * OMCI_QUEUES_PER_UNI)
#define OMCI_TOTAL_PQ_COUNT        (OMCI_US_PQ_COUNT + OMCI_DS_PQ_COUNT)
#define OMCI_TOTAL_GEM_PORT_COUNT  256u
#define OMCI_VEIP_ENTITY           0x0a01u

static void put_be16(uint8_t *dst, uint16_t v)
{
	dst[0] = (uint8_t)(v >> 8);
	dst[1] = (uint8_t)(v & 0xffu);
}

static void put_be32(uint8_t *dst, uint32_t v)
{
	dst[0] = (uint8_t)(v >> 24);
	dst[1] = (uint8_t)((v >> 16) & 0xffu);
	dst[2] = (uint8_t)((v >> 8) & 0xffu);
	dst[3] = (uint8_t)(v & 0xffu);
}

static int key_cmp(const uint8_t *a, size_t a_len, const uint8_t *b, size_t b_len)
{
	size_t min_len = (a_len < b_len) ? a_len : b_len;
	int c = (min_len > 0u) ? memcmp(a, b, min_len) : 0;

	if (c != 0)
		return c;
	if (a_len < b_len)
		return -1;
	if (a_len > b_len)
		return 1;
	return 0;
}

static void attr_free(omci_attr_t *attr)
{
	if (attr->rows) {
		free(attr->rows);
		attr->rows = NULL;
	}
	attr->row_count = 0u;
	attr->row_cap = 0u;
}

static void entity_free(omci_entity_t *ent)
{
	size_t i;

	for (i = 0u; i < OMCI_MAX_ATTRS; i++)
		attr_free(&ent->attrs[i]);
	memset(ent, 0, sizeof(*ent));
}

static int table_clear(omci_attr_t *attr)
{
	attr->row_count = 0u;
	return 0;
}

static int table_upsert(omci_attr_t *attr, const uint8_t *key, size_t key_len,
			const uint8_t *val, size_t val_len)
{
	size_t i;
	size_t pos = attr->row_count;

	if (key_len > OMCI_MAX_TABLE_KEY_LEN || val_len > OMCI_MAX_TABLE_ROW_LEN)
		return -EINVAL;

	for (i = 0u; i < attr->row_count; i++) {
		int c = key_cmp(attr->rows[i].key, attr->rows[i].key_len, key, key_len);

		if (c == 0) {
			memcpy(attr->rows[i].val, val, val_len);
			attr->rows[i].val_len = (uint8_t)val_len;
			return 0;
		}
		if (c > 0) {
			pos = i;
			break;
		}
	}

	if (attr->row_count >= OMCI_MAX_TABLE_ROWS)
		return -ENOSPC;

	if (attr->row_count == attr->row_cap) {
		size_t new_cap = (attr->row_cap == 0u) ? 8u : attr->row_cap * 2u;
		omci_table_row_t *grown;

		if (new_cap > OMCI_MAX_TABLE_ROWS)
			new_cap = OMCI_MAX_TABLE_ROWS;
		grown = realloc(attr->rows, new_cap * sizeof(*grown));
		if (!grown)
			return -ENOMEM;
		attr->rows = grown;
		attr->row_cap = new_cap;
	}

	if (pos < attr->row_count) {
		memmove(&attr->rows[pos + 1u], &attr->rows[pos],
			(attr->row_count - pos) * sizeof(attr->rows[0]));
	}
	memset(&attr->rows[pos], 0, sizeof(attr->rows[pos]));
	memcpy(attr->rows[pos].key, key, key_len);
	attr->rows[pos].key_len = (uint8_t)key_len;
	memcpy(attr->rows[pos].val, val, val_len);
	attr->rows[pos].val_len = (uint8_t)val_len;
	attr->row_count++;
	return 0;
}

static void table_remove(omci_attr_t *attr, const uint8_t *key, size_t key_len)
{
	size_t i;

	for (i = 0u; i < attr->row_count; i++) {
		if (key_cmp(attr->rows[i].key, attr->rows[i].key_len, key, key_len) == 0) {
			if (i + 1u < attr->row_count) {
				memmove(&attr->rows[i], &attr->rows[i + 1u],
					(attr->row_count - i - 1u) * sizeof(attr->rows[0]));
			}
			attr->row_count--;
			return;
		}
	}
}

static omci_attr_t *entity_attr(omci_entity_t *ent, uint8_t index)
{
	if (!ent || index < 1u || index > OMCI_MAX_ATTRS)
		return NULL;
	if (!ent->attrs[index - 1u].present)
		return NULL;
	return &ent->attrs[index - 1u];
}

static const omci_attr_t *entity_attr_const(const omci_entity_t *ent, uint8_t index)
{
	if (!ent || index < 1u || index > OMCI_MAX_ATTRS)
		return NULL;
	if (!ent->attrs[index - 1u].present)
		return NULL;
	return &ent->attrs[index - 1u];
}

static void set_scalar_attr(omci_entity_t *ent, uint8_t index, bool writable,
			    const uint8_t *val, size_t len)
{
	omci_attr_t *a = &ent->attrs[index - 1u];

	memset(a, 0, sizeof(*a));
	a->present = true;
	a->index = index;
	a->writable = writable;
	a->is_table = false;
	a->upload = true;
	a->len = len;
	if (val && len > 0u)
		memcpy(a->value, val, len);
}

static void set_table_attr(omci_entity_t *ent, uint8_t index, bool writable, size_t row_len)
{
	omci_attr_t *a = &ent->attrs[index - 1u];

	memset(a, 0, sizeof(*a));
	a->present = true;
	a->index = index;
	a->writable = writable;
	a->is_table = true;
	a->upload = false;
	a->len = row_len;
}

static int entity_from_def(uint16_t class_id, const uint8_t *payload, size_t payload_len,
			   omci_entity_t *out)
{
	const omci_me_def_t *def = omci_schema_find(class_id);
	size_t i;

	if (!def || !out)
		return -EINVAL;

	memset(out, 0, sizeof(*out));
	out->class_id = class_id;

	for (i = 0u; i < def->attr_count; i++) {
		const omci_attr_def_t *ad = &def->attrs[i];
		omci_attr_t *a;

		if (ad->index < 1u || ad->index > OMCI_MAX_ATTRS)
			return -EINVAL;
		a = &out->attrs[ad->index - 1u];
		a->present = true;
		a->index = ad->index;
		a->writable = (ad->access == OMCI_ACCESS_RW);
		a->is_table = (ad->kind == OMCI_ATTR_TABLE);
		a->upload = ad->upload;
		a->len = ad->length;

		if (!a->is_table) {
			bool copied = false;

			if (ad->length > OMCI_MAX_SCALAR_LEN)
				return -EINVAL;
			if (payload && ad->create_kind == OMCI_CREATE_REQUIRED) {
				if (ad->create_offset > payload_len ||
				    ad->length > payload_len - ad->create_offset)
					return -EINVAL;
				memcpy(a->value, payload + ad->create_offset, ad->length);
				copied = true;
			} else if (payload && ad->create_kind == OMCI_CREATE_OPTIONAL) {
				if (ad->create_offset <= payload_len &&
				    ad->length <= payload_len - ad->create_offset) {
					memcpy(a->value, payload + ad->create_offset, ad->length);
					copied = true;
				}
			}
			if (!copied) {
				if (ad->default_val && ad->default_len == ad->length)
					memcpy(a->value, ad->default_val, ad->length);
				else
					memset(a->value, 0, ad->length);
			}
		}
	}
	return 0;
}

static bool entity_equal(const omci_entity_t *a, const omci_entity_t *b)
{
	size_t i;

	for (i = 0u; i < OMCI_MAX_ATTRS; i++) {
		const omci_attr_t *aa = &a->attrs[i];
		const omci_attr_t *bb = &b->attrs[i];

		if (aa->present != bb->present)
			return false;
		if (!aa->present)
			continue;
		if (aa->index != bb->index || aa->writable != bb->writable ||
		    aa->is_table != bb->is_table || aa->upload != bb->upload ||
		    aa->len != bb->len)
			return false;
		if (aa->is_table) {
			if (aa->row_count != bb->row_count)
				return false;
			for (size_t r = 0u; r < aa->row_count; r++) {
				if (aa->rows[r].key_len != bb->rows[r].key_len ||
				    aa->rows[r].val_len != bb->rows[r].val_len ||
				    memcmp(aa->rows[r].key, bb->rows[r].key, aa->rows[r].key_len) != 0 ||
				    memcmp(aa->rows[r].val, bb->rows[r].val, aa->rows[r].val_len) != 0)
					return false;
			}
		} else {
			if (aa->len > 0u && memcmp(aa->value, bb->value, aa->len) != 0)
				return false;
		}
	}
	return true;
}

static int entity_key_cmp(uint16_t c1, uint16_t e1, uint16_t c2, uint16_t e2)
{
	if (c1 != c2)
		return (c1 < c2) ? -1 : 1;
	if (e1 != e2)
		return (e1 < e2) ? -1 : 1;
	return 0;
}

static int mib_find_index(const omci_mib_t *mib, uint16_t class_id, uint16_t entity_id,
			  size_t *out_pos)
{
	size_t lo = 0u;
	size_t hi = mib->entity_count;

	while (lo < hi) {
		size_t mid = lo + (hi - lo) / 2u;
		int c = entity_key_cmp(mib->entities[mid].class_id,
				       mib->entities[mid].entity_id,
				       class_id, entity_id);
		if (c == 0) {
			if (out_pos)
				*out_pos = mid;
			return 0;
		}
		if (c < 0)
			lo = mid + 1u;
		else
			hi = mid;
	}
	if (out_pos)
		*out_pos = lo;
	return -ENOENT;
}

static omci_entity_t *mib_find(omci_mib_t *mib, uint16_t class_id, uint16_t entity_id)
{
	size_t pos;

	if (mib_find_index(mib, class_id, entity_id, &pos) != 0)
		return NULL;
	return &mib->entities[pos];
}

const omci_entity_t *omci_mib_find_const(const omci_mib_t *mib, uint16_t class_id, uint16_t entity_id)
{
	size_t pos;

	if (!mib || !mib->entities)
		return NULL;
	if (mib_find_index(mib, class_id, entity_id, &pos) != 0)
		return NULL;
	return &mib->entities[pos];
}

static int mib_insert_move(omci_mib_t *mib, uint16_t class_id, uint16_t entity_id,
			   bool olt_created, omci_entity_t *src)
{
	size_t pos;

	if (mib_find_index(mib, class_id, entity_id, &pos) == 0) {
		entity_free(&mib->entities[pos]);
	} else {
		if (mib->entity_count >= OMCI_MAX_ENTITIES) {
			entity_free(src);
			return -ENOSPC;
		}
		if (pos < mib->entity_count) {
			memmove(&mib->entities[pos + 1u], &mib->entities[pos],
				(mib->entity_count - pos) * sizeof(mib->entities[0]));
		}
		mib->entity_count++;
	}

	mib->entities[pos] = *src;
	mib->entities[pos].in_use = true;
	mib->entities[pos].olt_created = olt_created;
	mib->entities[pos].class_id = class_id;
	mib->entities[pos].entity_id = entity_id;
	memset(src, 0, sizeof(*src));
	return 0;
}

static void mib_remove(omci_mib_t *mib, uint16_t class_id, uint16_t entity_id)
{
	size_t pos;

	if (mib_find_index(mib, class_id, entity_id, &pos) != 0)
		return;
	entity_free(&mib->entities[pos]);
	if (pos + 1u < mib->entity_count) {
		memmove(&mib->entities[pos], &mib->entities[pos + 1u],
			(mib->entity_count - pos - 1u) * sizeof(mib->entities[0]));
	}
	mib->entity_count--;
	memset(&mib->entities[mib->entity_count], 0, sizeof(mib->entities[0]));
}

static void mib_clear_entities(omci_mib_t *mib)
{
	size_t i;

	if (!mib->entities)
		return;
	for (i = 0u; i < mib->entity_count; i++)
		entity_free(&mib->entities[i]);
	mib->entity_count = 0u;
}

static void build_priority_queue(uint16_t related_port, uint16_t priority, omci_entity_t *ent)
{
	uint8_t b1 = 1u;
	uint8_t unused[2] = { 0xffu, 0xffu };
	uint8_t qsize[2] = { 0x00u, 0x04u };
	uint8_t related[4];
	uint8_t zero2[2] = { 0u, 0u };
	uint8_t zero4[4] = { 0u, 0u, 0u, 0u };

	memset(ent, 0, sizeof(*ent));
	put_be16(&related[0], related_port);
	put_be16(&related[2], priority);

	set_scalar_attr(ent, 1u, false, &b1, 1u);
	set_scalar_attr(ent, 2u, false, unused, 2u);
	set_scalar_attr(ent, 3u, true, qsize, 2u);
	set_scalar_attr(ent, 6u, true, related, 4u);
	set_scalar_attr(ent, 7u, true, zero2, 2u);
	set_scalar_attr(ent, 8u, true, &b1, 1u);
	set_scalar_attr(ent, 9u, true, zero2, 2u);
	set_scalar_attr(ent, 10u, true, zero4, 4u);
	set_scalar_attr(ent, 11u, true, unused, 2u);
	set_scalar_attr(ent, 12u, true, zero2, 2u);
}

static int build_omci_capability_entity(bool enhanced_security, omci_entity_t *ent)
{
	const omci_me_def_t *table;
	size_t count = 0u;
	size_t i;
	uint8_t action;
	omci_attr_t *class_tbl;
	omci_attr_t *msg_tbl;
	int rc;

	rc = entity_from_def(OMCI_CLASS_OMCI, NULL, 0u, ent);
	if (rc != 0)
		return rc;

	table = omci_schema_table(&count);
	class_tbl = entity_attr(ent, 1u);
	msg_tbl = entity_attr(ent, 2u);
	if (!class_tbl || !msg_tbl) {
		entity_free(ent);
		return -EINVAL;
	}

	/*
	 * Class 351 lies in the vendor-specific range 350..399. OLTs create it without
	 * checking this table; advertising it could invite another vendor's layout.
	 */
	for (i = 0u; i < count; i++) {
		uint16_t cid = table[i].class_id;
		uint8_t row[2];

		if (!enhanced_security && cid == OMCI_CLASS_ENHANCED_SECURITY_CONTROL)
			continue;
		if (cid == OMCI_CLASS_VENDOR_351)
			continue;
		put_be16(row, cid);
		rc = table_upsert(class_tbl, row, 2u, row, 2u);
		if (rc != 0) {
			entity_free(ent);
			return rc;
		}
	}

	for (action = 0u; action < 32u; action++) {
		bool supported = false;

		for (i = 0u; i < count; i++) {
			if (omci_schema_supports_action(&table[i], action)) {
				supported = true;
				break;
			}
		}
		if (supported) {
			rc = table_upsert(msg_tbl, &action, 1u, &action, 1u);
			if (rc != 0) {
				entity_free(ent);
				return rc;
			}
		}
	}
	return 0;
}

static int mib_populate_autonomous(omci_mib_t *mib)
{
	const pon_omci_config_t *cfg = &mib->cfg;
	omci_entity_t ent;
	uint8_t tmp24[24];
	uint8_t tmp20[20];
	uint8_t tmp14[14];
	uint8_t tmp12[12];
	uint8_t tmp4[4];
	uint8_t tmp2[2];
	uint8_t b0 = 0u, b1 = 1u, b2 = 2u, b2f = 0x2fu;
	uint8_t zero4[4] = { 0u, 0u, 0u, 0u };
	uint8_t zero2[2] = { 0u, 0u };
	uint8_t unused[2] = { 0xffu, 0xffu };
	uint16_t off;
	int rc = 0;

	/* ONU Data */
	memset(&ent, 0, sizeof(ent));
	set_scalar_attr(&ent, 1u, true, &b0, 1u);
	rc |= mib_insert_move(mib, OMCI_CLASS_ONU_DATA, 0u, false, &ent);

	/* Software image 0 (active) & 1 (valid standby) */
	pon_fixed_width_left(cfg->sw_version, cfg->sw_version_len, tmp14, sizeof(tmp14));
	memset(&ent, 0, sizeof(ent));
	set_scalar_attr(&ent, 1u, false, tmp14, 14u);
	set_scalar_attr(&ent, 2u, false, &b1, 1u);
	set_scalar_attr(&ent, 3u, false, &b1, 1u);
	set_scalar_attr(&ent, 4u, false, &b1, 1u);
	rc |= mib_insert_move(mib, OMCI_CLASS_SOFTWARE_IMAGE, 0u, false, &ent);

	memset(&ent, 0, sizeof(ent));
	set_scalar_attr(&ent, 1u, false, tmp14, 14u);
	set_scalar_attr(&ent, 2u, false, &b0, 1u);
	set_scalar_attr(&ent, 3u, false, &b0, 1u);
	set_scalar_attr(&ent, 4u, false, &b1, 1u);
	rc |= mib_insert_move(mib, OMCI_CLASS_SOFTWARE_IMAGE, 1u, false, &ent);

	/* ONU-G */
	memset(&ent, 0, sizeof(ent));
	pon_fixed_width_left(cfg->vendor_id, cfg->vendor_id_len, tmp4, sizeof(tmp4));
	set_scalar_attr(&ent, 1u, false, tmp4, 4u);
	pon_fixed_width_left(cfg->hw_version, cfg->hw_version_len, tmp14, sizeof(tmp14));
	set_scalar_attr(&ent, 2u, false, tmp14, 14u);
	set_scalar_attr(&ent, 3u, false, mib->onu_serial, 8u);
	/* Option 2 advertises priority-controlled scheduling with rate-controlled shaping. */
	set_scalar_attr(&ent, 4u, false, &b2, 1u);
	set_scalar_attr(&ent, 5u, false, &b0, 1u);
	set_scalar_attr(&ent, 6u, true, &b0, 1u);
	set_scalar_attr(&ent, 7u, true, &b0, 1u);
	set_scalar_attr(&ent, 8u, false, &b0, 1u);
	set_scalar_attr(&ent, 9u, false, &b0, 1u);
	pon_fixed_width_left(cfg->loid, cfg->loid_len, tmp24, sizeof(tmp24));
	set_scalar_attr(&ent, 10u, false, tmp24, 24u);
	pon_fixed_width_left(cfg->loid_password, cfg->loid_password_len, tmp12, sizeof(tmp12));
	set_scalar_attr(&ent, 11u, false, tmp12, 12u);
	set_scalar_attr(&ent, 12u, true, &b0, 1u);
	set_scalar_attr(&ent, 13u, false, &b0, 1u);
	rc |= mib_insert_move(mib, OMCI_CLASS_ONU_G, 0u, false, &ent);

	/* ONU2-G */
	memset(&ent, 0, sizeof(ent));
	pon_fixed_width_left(cfg->equipment_id, cfg->equipment_id_len, tmp20, sizeof(tmp20));
	set_scalar_attr(&ent, 1u, false, tmp20, 20u);
	set_scalar_attr(&ent, 2u, false, &cfg->omcc_version, 1u);
	set_scalar_attr(&ent, 3u, false, zero2, 2u);
	set_scalar_attr(&ent, 4u, false, &b1, 1u);
	set_scalar_attr(&ent, 5u, true, &b1, 1u);
	put_be16(tmp2, OMCI_TOTAL_PQ_COUNT);
	set_scalar_attr(&ent, 6u, false, tmp2, 2u);
	{
		uint8_t tc = (uint8_t)OMCI_TCONT_COUNT;
		set_scalar_attr(&ent, 7u, false, &tc, 1u);
	}
	set_scalar_attr(&ent, 8u, false, &b1, 1u);
	put_be16(tmp2, OMCI_TOTAL_GEM_PORT_COUNT);
	set_scalar_attr(&ent, 9u, false, tmp2, 2u);
	set_scalar_attr(&ent, 10u, false, zero4, 4u);
	set_scalar_attr(&ent, 11u, false, zero2, 2u);
	set_scalar_attr(&ent, 12u, true, &b0, 1u);
	put_be16(tmp2, 0x003fu);
	set_scalar_attr(&ent, 13u, false, tmp2, 2u);
	put_be16(tmp2, 0x0001u);
	set_scalar_attr(&ent, 14u, true, tmp2, 2u);
	rc |= mib_insert_move(mib, OMCI_CLASS_ONU2_G, 0u, false, &ent);

	/* PPTP Ethernet UNI (1..=4) */
	for (off = 1u; off <= OMCI_ETHERNET_UNI_COUNT; off++) {
		memset(&ent, 0, sizeof(ent));
		set_scalar_attr(&ent, 1u, true, &b2f, 1u);
		set_scalar_attr(&ent, 2u, false, &b2f, 1u);
		set_scalar_attr(&ent, 3u, true, &b0, 1u);
		set_scalar_attr(&ent, 4u, true, &b0, 1u);
		set_scalar_attr(&ent, 5u, true, &b0, 1u);
		set_scalar_attr(&ent, 6u, false, &b1, 1u);
		set_scalar_attr(&ent, 7u, false, &b0, 1u);
		put_be16(tmp2, 0x05eeu);
		set_scalar_attr(&ent, 8u, true, tmp2, 2u);
		set_scalar_attr(&ent, 9u, true, &b0, 1u);
		set_scalar_attr(&ent, 10u, true, zero2, 2u);
		set_scalar_attr(&ent, 11u, true, &b0, 1u);
		set_scalar_attr(&ent, 12u, true, &b0, 1u);
		set_scalar_attr(&ent, 13u, true, &b0, 1u);
		set_scalar_attr(&ent, 14u, true, &b0, 1u);
		set_scalar_attr(&ent, 15u, true, &b0, 1u);
		rc |= mib_insert_move(mib, OMCI_CLASS_PPTP_ETHERNET_UNI, off, false, &ent);
	}

	/* ONU Power Shedding */
	memset(&ent, 0, sizeof(ent));
	set_scalar_attr(&ent, 1u, true, zero2, 2u);
	set_scalar_attr(&ent, 2u, true, zero2, 2u);
	set_scalar_attr(&ent, 4u, true, zero2, 2u);
	set_scalar_attr(&ent, 5u, true, zero2, 2u);
	set_scalar_attr(&ent, 6u, true, zero2, 2u);
	set_scalar_attr(&ent, 7u, true, zero2, 2u);
	set_scalar_attr(&ent, 8u, true, zero2, 2u);
	set_scalar_attr(&ent, 9u, true, zero2, 2u);
	set_scalar_attr(&ent, 10u, true, zero2, 2u);
	set_scalar_attr(&ent, 11u, true, zero2, 2u);
	set_scalar_attr(&ent, 12u, false, &b0, 1u);
	rc |= mib_insert_move(mib, OMCI_CLASS_ONU_POWER_SHEDDING, 0u, false, &ent);

	/* CUC & CTC ONU capability MEs */
	{
		const uint8_t cuc_op[4] = { 'C', 'U', 'C', 0 };
		const uint8_t ctc_op[4] = { 'C', 'T', 'C', 0 };
		uint8_t v3 = 3u;

		memset(&ent, 0, sizeof(ent));
		set_scalar_attr(&ent, 1u, false, cuc_op, 4u);
		set_scalar_attr(&ent, 2u, false, &v3, 1u);
		set_scalar_attr(&ent, 3u, false, &b1, 1u);
		set_scalar_attr(&ent, 4u, false, &b2, 1u);
		rc |= mib_insert_move(mib, OMCI_CLASS_CUC_ONU_CAPABILITY, 0u, false, &ent);

		memset(&ent, 0, sizeof(ent));
		set_scalar_attr(&ent, 1u, false, ctc_op, 4u);
		set_scalar_attr(&ent, 2u, false, &b1, 1u);
		set_scalar_attr(&ent, 3u, false, &b1, 1u);
		set_scalar_attr(&ent, 4u, false, &b2, 1u);
		rc |= mib_insert_move(mib, OMCI_CLASS_ONU_CAPABILITY, 0u, false, &ent);
	}

	/* CTC LOID Authentication */
	memset(&ent, 0, sizeof(ent));
	pon_fixed_width_left(cfg->operator_id, cfg->operator_id_len, tmp4, sizeof(tmp4));
	set_scalar_attr(&ent, 1u, false, tmp4, 4u);
	pon_fixed_width_left(cfg->loid, cfg->loid_len, tmp24, sizeof(tmp24));
	set_scalar_attr(&ent, 2u, false, tmp24, 24u);
	pon_fixed_width_left(cfg->loid_password, cfg->loid_password_len, tmp12, sizeof(tmp12));
	set_scalar_attr(&ent, 3u, false, tmp12, 12u);
	set_scalar_attr(&ent, 4u, true, &b0, 1u);
	rc |= mib_insert_move(mib, OMCI_CLASS_CTC_LOID_AUTH, 0u, false, &ent);

	/* Enhanced Security Control (Class 332) */
	if (mib->enhanced_security) {
		uint8_t zero16[16];
		uint8_t key_len[2] = { 0x00u, 128u };

		memset(zero16, 0, sizeof(zero16));
		memset(&ent, 0, sizeof(ent));
		set_scalar_attr(&ent, 1u, true, zero16, 16u);
		set_table_attr(&ent, 2u, true, 17u);
		set_scalar_attr(&ent, 3u, true, &b0, 1u);
		set_scalar_attr(&ent, 4u, false, &b1, 1u);
		set_table_attr(&ent, 5u, false, 16u);
		set_table_attr(&ent, 6u, false, 16u);
		set_table_attr(&ent, 7u, true, 17u);
		set_scalar_attr(&ent, 8u, true, &b0, 1u);
		set_scalar_attr(&ent, 9u, false, &b0, 1u);
		set_scalar_attr(&ent, 10u, false, zero16, 16u);
		set_table_attr(&ent, 11u, true, 18u);
		set_scalar_attr(&ent, 12u, false, key_len, 2u);
		rc |= mib_insert_move(mib, OMCI_CLASS_ENHANCED_SECURITY_CONTROL, 0u, false, &ent);
	}

	/* T-CONT 0x8000..0x800f */
	for (off = 0u; off < OMCI_TCONT_COUNT; off++) {
		memset(&ent, 0, sizeof(ent));
		set_scalar_attr(&ent, 1u, true, unused, 2u);
		set_scalar_attr(&ent, 2u, false, &b1, 1u);
		set_scalar_attr(&ent, 3u, true, &b0, 1u);
		rc |= mib_insert_move(mib, OMCI_CLASS_TCONT,
				      (uint16_t)(OMCI_TCONT_FIRST_ENTITY + off), false, &ent);
	}

	/* Upstream priority queues (128) */
	for (off = 0u; off < OMCI_US_PQ_COUNT; off++) {
		uint16_t eid = (uint16_t)(OMCI_TCONT_FIRST_ENTITY + off);
		uint16_t tcont_id = (uint16_t)(OMCI_TCONT_FIRST_ENTITY + (off / OMCI_QUEUES_PER_TCONT));
		uint16_t prio = (uint16_t)(7u - (off % OMCI_QUEUES_PER_TCONT));

		build_priority_queue(tcont_id, prio, &ent);
		rc |= mib_insert_move(mib, OMCI_CLASS_PRIORITY_QUEUE, eid, false, &ent);
	}

	/* Downstream priority queues (32) */
	for (off = 0u; off < OMCI_DS_PQ_COUNT; off++) {
		uint16_t uni_id = (uint16_t)(1u + (off / OMCI_QUEUES_PER_UNI));
		uint16_t prio = (uint16_t)(off % OMCI_QUEUES_PER_UNI);

		build_priority_queue((uint16_t)(0x0100u + uni_id), prio, &ent);
		rc |= mib_insert_move(mib, OMCI_CLASS_PRIORITY_QUEUE, off, false, &ent);
	}

	/* Traffic schedulers (16) */
	for (off = 0u; off < OMCI_TCONT_COUNT; off++) {
		uint16_t eid = (uint16_t)(OMCI_TCONT_FIRST_ENTITY + off);

		memset(&ent, 0, sizeof(ent));
		put_be16(tmp2, eid);
		set_scalar_attr(&ent, 1u, true, tmp2, 2u);
		set_scalar_attr(&ent, 2u, false, zero2, 2u);
		set_scalar_attr(&ent, 3u, true, &b1, 1u);
		set_scalar_attr(&ent, 4u, true, &b0, 1u);
		rc |= mib_insert_move(mib, OMCI_CLASS_TRAFFIC_SCHEDULER, eid, false, &ent);
	}

	/* ALCL HGU integrated circuit pack */
	if (cfg->alcl_hgu) {
		if (entity_from_def(OMCI_CLASS_CIRCUIT_PACK, NULL, 0u, &ent) != 0)
			return -EINVAL;
		rc |= mib_insert_move(mib, OMCI_CLASS_CIRCUIT_PACK, 0xffffu, false, &ent);
	}

	/* VEIP */
	{
		uint8_t zero25[25];

		memset(zero25, 0, sizeof(zero25));
		memset(&ent, 0, sizeof(ent));
		set_scalar_attr(&ent, 1u, true, &b0, 1u);
		set_scalar_attr(&ent, 2u, false, &b0, 1u);
		set_scalar_attr(&ent, 3u, true, zero25, 25u);
		set_scalar_attr(&ent, 4u, true, unused, 2u);
		set_scalar_attr(&ent, 5u, false, zero2, 2u);
		rc |= mib_insert_move(mib, OMCI_CLASS_VEIP,
				      cfg->alcl_hgu ? 0xff01u : OMCI_VEIP_ENTITY, false, &ent);
	}

	/* OLT-G */
	if (entity_from_def(OMCI_CLASS_OLT_G, NULL, 0u, &ent) != 0)
		return -EINVAL;
	rc |= mib_insert_move(mib, OMCI_CLASS_OLT_G, 0u, false, &ent);

	/* ANI-G */
	{
		uint16_t ani_id = 1u;
		omci_attr_t *a1, *a2, *a3;

		if (entity_from_def(OMCI_CLASS_ANI_G, NULL, 0u, &ent) != 0)
			return -EINVAL;
		a1 = entity_attr(&ent, 1u);
		a2 = entity_attr(&ent, 2u);
		a3 = entity_attr(&ent, 3u);
		if (a2)
			put_be16(a2->value, OMCI_TCONT_COUNT);
		if (a3)
			put_be16(a3->value, 48u);
		if (cfg->alcl_hgu) {
			if (a1)
				a1->value[0] = 1u;
			ani_id = 0x8001u;
		}
		rc |= mib_insert_move(mib, OMCI_CLASS_ANI_G, ani_id, false, &ent);
	}

	/* UNI-G (1..=4) */
	for (off = 1u; off <= OMCI_ETHERNET_UNI_COUNT; off++) {
		if (entity_from_def(OMCI_CLASS_UNI_G, NULL, 0u, &ent) != 0)
			return -EINVAL;
		rc |= mib_insert_move(mib, OMCI_CLASS_UNI_G, off, false, &ent);
	}

	/* OMCI capability entity */
	if (build_omci_capability_entity(mib->enhanced_security, &ent) != 0)
		return -ENOMEM;
	rc |= mib_insert_move(mib, OMCI_CLASS_OMCI, 0u, false, &ent);

	return (rc == 0) ? 0 : -ENOMEM;
}

int omci_mib_init(omci_mib_t *mib, const pon_omci_config_t *cfg)
{
	if (!mib || !cfg)
		return -EINVAL;
	memset(mib, 0, sizeof(*mib));
	mib->cfg = *cfg;
	mib->enhanced_security = !cfg->disable_enhanced_security;
	pon_omci_encode_onu_serial(cfg, mib->onu_serial);

	mib->entities = calloc(OMCI_MAX_ENTITIES, sizeof(*mib->entities));
	if (!mib->entities)
		return -ENOMEM;

	if (mib_populate_autonomous(mib) != 0) {
		omci_mib_destroy(mib);
		return -ENOMEM;
	}
	return 0;
}

void omci_mib_destroy(omci_mib_t *mib)
{
	if (!mib)
		return;
	mib_clear_entities(mib);
	free(mib->entities);
	mib->entities = NULL;
	free(mib->table_snapshot.bytes);
	mib->table_snapshot.bytes = NULL;
	mib->table_snapshot.valid = false;
	mib->table_snapshot.len = 0u;
	free(mib->upload_records);
	mib->upload_records = NULL;
	mib->upload_count = 0u;
	mib->upload_cap = 0u;
	mib->has_pending_msk = false;
	mib->avc_count = 0u;
}

void omci_mib_set_onu_serial(omci_mib_t *mib, const uint8_t serial[8])
{
	omci_entity_t *onu_g;
	omci_attr_t *attr;

	if (!mib || !serial)
		return;
	memcpy(mib->onu_serial, serial, 8u);
	onu_g = mib_find(mib, OMCI_CLASS_ONU_G, 0u);
	attr = entity_attr(onu_g, 3u);
	if (attr && attr->len == 8u)
		memcpy(attr->value, serial, 8u);
}

bool omci_mib_take_pending_msk(omci_mib_t *mib, uint8_t out_msk[16])
{
	if (!mib || !mib->has_pending_msk)
		return false;
	if (out_msk)
		memcpy(out_msk, mib->pending_msk, 16u);
	mib->has_pending_msk = false;
	memset(mib->pending_msk, 0, sizeof(mib->pending_msk));
	return true;
}

static void queue_avc(omci_mib_t *mib, uint8_t attr_index,
		      const uint8_t *val, size_t val_len)
{
	omci_avc_t *avc;

	if (mib->avc_count >= OMCI_MAX_AVCS || val_len > OMCI_AVC_MAX_VALUE_LEN)
		return;
	avc = &mib->avcs[mib->avc_count++];
	avc->class_id = OMCI_CLASS_ENHANCED_SECURITY_CONTROL;
	avc->entity_id = 0u;
	avc->attribute_mask = omci_attribute_bit(attr_index);
	avc->value_len = val_len;
	if (val_len > 0u)
		memcpy(avc->value, val, val_len);
}

static void queue_table_avc(omci_mib_t *mib, uint8_t attr_index, size_t byte_len)
{
	uint8_t buf[4];

	put_be32(buf, (uint32_t)byte_len);
	queue_avc(mib, attr_index, buf, sizeof(buf));
}

static void set_enhanced_auth_state(omci_mib_t *mib, uint8_t state)
{
	omci_entity_t *ent = mib_find(mib, OMCI_CLASS_ENHANCED_SECURITY_CONTROL, 0u);
	omci_attr_t *attr = entity_attr(ent, 9u);

	if (attr && attr->len >= 1u)
		attr->value[0] = state;
	queue_avc(mib, 9u, &state, 1u);
}

void omci_mib_complete_msk_install(omci_mib_t *mib, bool installed)
{
	if (!mib)
		return;
	set_enhanced_auth_state(mib, installed ? 3u : 4u);
}

size_t omci_mib_take_avcs(omci_mib_t *mib, omci_avc_t out[OMCI_MAX_AVCS])
{
	size_t n;

	if (!mib || !out)
		return 0u;
	n = mib->avc_count;
	if (n > 0u)
		memcpy(out, mib->avcs, n * sizeof(out[0]));
	mib->avc_count = 0u;
	return n;
}

static void increment_mib_sync(omci_mib_t *mib)
{
	omci_entity_t *onu_data = mib_find(mib, OMCI_CLASS_ONU_DATA, 0u);
	omci_attr_t *sync = entity_attr(onu_data, 1u);

	if (!sync || sync->len < 1u)
		return;
	/* G.988 MIB Data Sync cycles through 1..255; zero represents reset state. */
	sync->value[0] = (sync->value[0] == 255u) ? 1u : (uint8_t)(sync->value[0] + 1u);
}

static int entity_error(const omci_mib_t *mib, const omci_request_t *req,
			omci_response_t *resp)
{
	uint8_t result;

	(void)mib;
	result = omci_schema_find(req->class_id)
		? OMCI_RESULT_UNKNOWN_INSTANCE
		: OMCI_RESULT_UNKNOWN_ME;
	return omci_resp_result(req, result, resp);
}

static int handle_create(omci_mib_t *mib, const omci_request_t *req,
			 omci_response_t *resp)
{
	const omci_me_def_t *def = omci_schema_find(req->class_id);
	omci_entity_t ent;
	omci_entity_t *existing;
	int rc;

	if (!def)
		return omci_resp_result(req, OMCI_RESULT_UNKNOWN_ME, resp);
	if (def->origin != OMCI_ORIGIN_OLT)
		return omci_resp_result(req, OMCI_RESULT_COMMAND_NOT_SUPPORTED, resp);

	rc = entity_from_def(req->class_id, req->payload, req->payload_len, &ent);
	if (rc != 0)
		return omci_resp_result(req, OMCI_RESULT_PARAMETER_ERROR, resp);

	existing = mib_find(mib, req->class_id, req->entity_id);
	if (existing) {
		/* Repeated Create recovers a lost response when content is identical. */
		uint8_t result = entity_equal(existing, &ent)
			? OMCI_RESULT_SUCCESS
			: OMCI_RESULT_INSTANCE_EXISTS;
		entity_free(&ent);
		return omci_resp_result(req, result, resp);
	}

	/* Reserve capacity for companion Class 79 before mutating MIB. */
	if (req->class_id == OMCI_CLASS_MAC_BRIDGE_PORT_CONFIG_DATA) {
		bool filter_exists = (mib_find(mib, OMCI_CLASS_MAC_BRIDGE_PORT_FILTER_PREASSIGN,
					       req->entity_id) != NULL);
		size_t needed = filter_exists ? 1u : 2u;

		if (mib->entity_count + needed > OMCI_MAX_ENTITIES) {
			entity_free(&ent);
			return omci_resp_result(req, OMCI_RESULT_PARAMETER_ERROR, resp);
		}
	}

	rc = mib_insert_move(mib, req->class_id, req->entity_id, true, &ent);
	if (rc != 0)
		return omci_resp_result(req, OMCI_RESULT_PARAMETER_ERROR, resp);

	if (req->class_id == OMCI_CLASS_MAC_BRIDGE_PORT_CONFIG_DATA) {
		omci_entity_t preassign;

		if (entity_from_def(OMCI_CLASS_MAC_BRIDGE_PORT_FILTER_PREASSIGN,
				    NULL, 0u, &preassign) == 0) {
			(void)mib_insert_move(mib, OMCI_CLASS_MAC_BRIDGE_PORT_FILTER_PREASSIGN,
					      req->entity_id, false, &preassign);
		}
	}
	increment_mib_sync(mib);
	return omci_resp_result(req, OMCI_RESULT_SUCCESS, resp);
}

static int handle_delete(omci_mib_t *mib, const omci_request_t *req,
			 omci_response_t *resp)
{
	omci_entity_t *existing = mib_find(mib, req->class_id, req->entity_id);

	if (!existing)
		return entity_error(mib, req, resp);
	if (!existing->olt_created)
		return omci_resp_result(req, OMCI_RESULT_COMMAND_NOT_SUPPORTED, resp);

	mib_remove(mib, req->class_id, req->entity_id);
	if (req->class_id == OMCI_CLASS_MAC_BRIDGE_PORT_CONFIG_DATA)
		mib_remove(mib, OMCI_CLASS_MAC_BRIDGE_PORT_FILTER_PREASSIGN, req->entity_id);
	increment_mib_sync(mib);
	return omci_resp_result(req, OMCI_RESULT_SUCCESS, resp);
}

static int handle_get(omci_mib_t *mib, const omci_request_t *req,
		      omci_response_t *resp)
{
	const omci_entity_t *ent = omci_mib_find_const(mib, req->class_id, req->entity_id);
	uint8_t values[OMCI_EXTENDED_MAX_PDU_LEN];
	size_t values_len = 0u;
	size_t cap = omci_request_get_capacity(req);
	uint16_t returned_mask = 0u;
	bool has_table = false;
	uint16_t table_mask = 0u;
	uint8_t *table_bytes = NULL;
	size_t table_len = 0u;
	uint8_t idx;

	if (!ent)
		return entity_error(mib, req, resp);
	if (req->attribute_mask == 0u)
		return omci_resp_result(req, OMCI_RESULT_PARAMETER_ERROR, resp);

	for (idx = 1u; idx <= 16u; idx++) {
		uint16_t bit = omci_attribute_bit(idx);
		const omci_attr_t *attr;

		if ((req->attribute_mask & bit) == 0u)
			continue;
		attr = entity_attr_const(ent, idx);
		if (!attr) {
			free(table_bytes);
			return omci_resp_result(req, OMCI_RESULT_ATTRIBUTE_FAILED, resp);
		}
		if (attr->is_table) {
			size_t total = 0u;
			size_t r;

			if ((req->attribute_mask & (uint16_t)(req->attribute_mask - 1u)) != 0u) {
				free(table_bytes);
				return omci_resp_result(req, OMCI_RESULT_PARAMETER_ERROR, resp);
			}
			for (r = 0u; r < attr->row_count; r++)
				total += attr->rows[r].val_len;
			if (total > 0u) {
				size_t off = 0u;

				table_bytes = malloc(total);
				if (!table_bytes)
					return omci_resp_result(req, OMCI_RESULT_PARAMETER_ERROR, resp);
				for (r = 0u; r < attr->row_count; r++) {
					memcpy(&table_bytes[off], attr->rows[r].val,
					       attr->rows[r].val_len);
					off += attr->rows[r].val_len;
				}
			}
			table_len = total;
			table_mask = bit;
			has_table = true;
			if (values_len + 4u > cap) {
				free(table_bytes);
				return omci_resp_result(req, OMCI_RESULT_PARAMETER_ERROR, resp);
			}
			put_be32(&values[values_len], (uint32_t)total);
			values_len += 4u;
			returned_mask |= bit;
			continue;
		}
		if (values_len + attr->len > cap) {
			free(table_bytes);
			return omci_resp_result(req, OMCI_RESULT_PARAMETER_ERROR, resp);
		}
		memcpy(&values[values_len], attr->value, attr->len);
		values_len += attr->len;
		returned_mask |= bit;
	}

	free(mib->table_snapshot.bytes);
	mib->table_snapshot.bytes = NULL;
	mib->table_snapshot.valid = false;
	mib->table_snapshot.len = 0u;
	if (has_table) {
		mib->table_snapshot.valid = true;
		mib->table_snapshot.class_id = req->class_id;
		mib->table_snapshot.entity_id = req->entity_id;
		mib->table_snapshot.attribute_mask = table_mask;
		mib->table_snapshot.bytes = table_bytes;
		mib->table_snapshot.len = table_len;
	}

	return omci_resp_get_success(req, returned_mask, values, values_len, resp);
}

static int handle_get_next(const omci_mib_t *mib, const omci_request_t *req,
			   omci_response_t *resp)
{
	uint16_t seq;
	size_t cap;
	size_t start;
	size_t chunk;

	if (!mib->table_snapshot.valid ||
	    mib->table_snapshot.class_id != req->class_id ||
	    mib->table_snapshot.entity_id != req->entity_id ||
	    mib->table_snapshot.attribute_mask != req->attribute_mask ||
	    req->content_len < 2u) {
		return omci_resp_result(req, OMCI_RESULT_PARAMETER_ERROR, resp);
	}

	seq = (uint16_t)(((uint16_t)req->content[0] << 8) | (uint16_t)req->content[1]);
	cap = omci_request_get_next_capacity(req);
	start = (size_t)seq * cap;
	if (mib->table_snapshot.len > 0u && start >= mib->table_snapshot.len)
		return omci_resp_result(req, OMCI_RESULT_PARAMETER_ERROR, resp);
	if (start >= mib->table_snapshot.len)
		chunk = 0u;
	else {
		chunk = mib->table_snapshot.len - start;
		if (chunk > cap)
			chunk = cap;
	}
	return omci_resp_get_next_success(req, mib->table_snapshot.attribute_mask,
					  mib->table_snapshot.bytes
						  ? mib->table_snapshot.bytes + start
						  : NULL,
					  chunk, resp);
}

typedef struct {
	uint8_t index;
	bool is_table;
	size_t len;
	const uint8_t *data;
} pending_set_t;

static int read_challenges(const omci_mib_t *mib, uint8_t attr_index, bool indexed,
			   uint8_t out[][16], size_t *out_count)
{
	const omci_entity_t *ent = omci_mib_find_const(mib, OMCI_CLASS_ENHANCED_SECURITY_CONTROL, 0u);
	const omci_attr_t *attr = entity_attr_const(ent, attr_index);
	size_t i;

	if (!attr || attr->row_count == 0u || attr->row_count > OMCI_MAX_CHALLENGES)
		return -EINVAL;
	for (i = 0u; i < attr->row_count; i++) {
		if (indexed) {
			if (attr->rows[i].val_len < 17u)
				return -EINVAL;
			memcpy(out[i], &attr->rows[i].val[1], 16u);
		} else {
			if (attr->rows[i].val_len < 16u)
				return -EINVAL;
			memcpy(out[i], &attr->rows[i].val[0], 16u);
		}
	}
	*out_count = attr->row_count;
	return 0;
}

static int enhanced_sec_step1(omci_mib_t *mib)
{
	uint8_t olt_ch[OMCI_MAX_CHALLENGES][16];
	uint8_t onu_ch[OMCI_MAX_CHALLENGES][16];
	uint8_t zero_id[8] = { 0u };
	uint8_t auth_res[16];
	size_t count = 0u;
	size_t i;
	omci_entity_t *ent;
	omci_attr_t *onu_tbl;
	omci_attr_t *res_tbl;
	int rc;

	rc = read_challenges(mib, 2u, true, olt_ch, &count);
	if (rc != 0)
		return rc;

	for (i = 0u; i < count; i++) {
		uint8_t rnd[16];

		if (pon_fill_random(rnd, sizeof(rnd)) != 0)
			return -EIO;
		omci_sec_onu_challenge(olt_ch[i], rnd, onu_ch[i]);
	}

	rc = omci_sec_auth_result(olt_ch, onu_ch, count, zero_id, true, auth_res);
	if (rc != 0)
		return rc;

	ent = mib_find(mib, OMCI_CLASS_ENHANCED_SECURITY_CONTROL, 0u);
	onu_tbl = entity_attr(ent, 5u);
	res_tbl = entity_attr(ent, 6u);
	if (!onu_tbl || !res_tbl)
		return -EINVAL;

	table_clear(onu_tbl);
	for (i = 0u; i < count; i++) {
		uint8_t key = (uint8_t)(i + 1u);

		rc = table_upsert(onu_tbl, &key, 1u, onu_ch[i], 16u);
		if (rc != 0)
			return rc;
	}
	table_clear(res_tbl);
	{
		uint8_t key = 1u;

		rc = table_upsert(res_tbl, &key, 1u, auth_res, 16u);
		if (rc != 0)
			return rc;
	}

	queue_table_avc(mib, 5u, count * 16u);
	queue_table_avc(mib, 6u, 16u);
	return 0;
}

static int enhanced_sec_step2(omci_mib_t *mib)
{
	uint8_t olt_ch[OMCI_MAX_CHALLENGES][16];
	uint8_t onu_ch[OMCI_MAX_CHALLENGES][16];
	uint8_t expected[16];
	uint8_t name[16];
	uint8_t msk[16];
	size_t olt_count = 0u;
	size_t onu_count = 0u;
	omci_entity_t *ent;
	const omci_attr_t *olt_res_tbl;
	omci_attr_t *name_attr;
	int rc;

	rc = read_challenges(mib, 2u, true, olt_ch, &olt_count);
	if (rc != 0)
		return rc;
	rc = read_challenges(mib, 5u, false, onu_ch, &onu_count);
	if (rc != 0 || olt_count != onu_count)
		return -EINVAL;

	rc = omci_sec_auth_result(olt_ch, onu_ch, olt_count, mib->onu_serial, false, expected);
	if (rc != 0)
		return rc;

	ent = mib_find(mib, OMCI_CLASS_ENHANCED_SECURITY_CONTROL, 0u);
	olt_res_tbl = entity_attr_const(ent, 7u);
	if (!olt_res_tbl || olt_res_tbl->row_count == 0u ||
	    olt_res_tbl->rows[0].val_len < 17u ||
	    memcmp(&olt_res_tbl->rows[0].val[1], expected, 16u) != 0) {
		set_enhanced_auth_state(mib, 4u);
		return 0;
	}

	if (omci_sec_msk_name(olt_ch, onu_ch, olt_count, name) != 0 ||
	    omci_sec_msk(olt_ch, onu_ch, olt_count, msk) != 0)
		return -EINVAL;

	name_attr = entity_attr(ent, 10u);
	if (!name_attr || name_attr->len != 16u)
		return -EINVAL;
	memcpy(name_attr->value, name, 16u);
	memcpy(mib->pending_msk, msk, 16u);
	mib->has_pending_msk = true;
	return 0;
}

static int apply_enhanced_sec_updates(omci_mib_t *mib, const pending_set_t *updates,
				      size_t count)
{
	omci_entity_t *ent = mib_find(mib, OMCI_CLASS_ENHANCED_SECURITY_CONTROL, 0u);
	bool run_step1 = false;
	bool run_step2 = false;
	size_t i;

	if (!ent)
		return -EINVAL;

	for (i = 0u; i < count; i++) {
		const pending_set_t *u = &updates[i];
		omci_attr_t *attr = entity_attr(ent, u->index);

		if (!attr)
			return -EINVAL;

		if ((u->index == 2u || u->index == 7u) && u->is_table) {
			omci_attr_t *status_attr = entity_attr(ent, (u->index == 2u) ? 3u : 8u);

			if (!status_attr || u->len < 17u)
				return -EINVAL;
			if (u->data[0] == 0u) {
				table_clear(attr);
			} else if (table_upsert(attr, &u->data[0], 1u, u->data, u->len) != 0) {
				return -ENOSPC;
			}
			status_attr->value[0] = 0u;
		} else if (u->index == 1u && !u->is_table) {
			omci_attr_t *s1 = entity_attr(ent, 3u);

			if (!s1 || u->len != 16u)
				return -EINVAL;
			memcpy(attr->value, u->data, 16u);
			s1->value[0] = 0u;
		} else if (u->index == 11u && u->is_table) {
			uint8_t op;

			if (u->len < 18u)
				return -EINVAL;
			op = (uint8_t)(u->data[0] & 0x03u);
			if (op == 0u) {
				if (table_upsert(attr, &u->data[1], 1u, u->data, u->len) != 0)
					return -ENOSPC;
			} else if (op == 1u) {
				table_remove(attr, &u->data[1], 1u);
			} else if (op == 2u) {
				table_clear(attr);
			} else {
				return -EINVAL;
			}
		} else if ((u->index == 3u || u->index == 8u) && !u->is_table && u->data[0] <= 1u) {
			bool rising = (attr->value[0] == 0u && u->data[0] == 1u);

			attr->value[0] = u->data[0];
			if (u->index == 3u && rising)
				run_step1 = true;
			if (u->index == 8u && rising)
				run_step2 = true;
		} else {
			return -EINVAL;
		}
	}

	if (run_step1 && enhanced_sec_step1(mib) != 0)
		return -EINVAL;
	if (run_step2 && enhanced_sec_step2(mib) != 0)
		return -EINVAL;
	return 0;
}

static bool all_ff(const uint8_t *p, size_t len)
{
	size_t i;

	for (i = 0u; i < len; i++) {
		if (p[i] != 0xffu)
			return false;
	}
	return true;
}

static int handle_set(omci_mib_t *mib, const omci_request_t *req,
		      omci_response_t *resp)
{
	omci_entity_t *ent = mib_find(mib, req->class_id, req->entity_id);
	pending_set_t updates[OMCI_MAX_ATTRS];
	size_t update_count = 0u;
	size_t cursor = 0u;
	size_t i;
	uint8_t idx;

	if (!ent)
		return entity_error(mib, req, resp);
	if (req->attribute_mask == 0u)
		return omci_resp_result(req, OMCI_RESULT_PARAMETER_ERROR, resp);

	for (idx = 1u; idx <= 16u; idx++) {
		uint16_t bit = omci_attribute_bit(idx);
		omci_attr_t *attr;

		if ((req->attribute_mask & bit) == 0u)
			continue;
		attr = entity_attr(ent, idx);
		if (!attr || !attr->writable)
			return omci_resp_result(req, OMCI_RESULT_ATTRIBUTE_FAILED, resp);
		if (attr->is_table &&
		    (req->attribute_mask & (uint16_t)(req->attribute_mask - 1u)) != 0u)
			return omci_resp_result(req, OMCI_RESULT_PARAMETER_ERROR, resp);
		if (attr->len > req->content_len - cursor)
			return omci_resp_result(req, OMCI_RESULT_PARAMETER_ERROR, resp);
		updates[update_count].index = idx;
		updates[update_count].is_table = attr->is_table;
		updates[update_count].len = attr->len;
		updates[update_count].data = req->content + cursor;
		update_count++;
		cursor += attr->len;
	}

	if (req->class_id == OMCI_CLASS_ENHANCED_SECURITY_CONTROL && req->entity_id == 0u) {
		if (apply_enhanced_sec_updates(mib, updates, update_count) != 0)
			return omci_resp_result(req, OMCI_RESULT_ATTRIBUTE_FAILED, resp);
		increment_mib_sync(mib);
		return omci_resp_result(req, OMCI_RESULT_SUCCESS, resp);
	}

	for (i = 0u; i < update_count; i++) {
		omci_attr_t *attr = entity_attr(ent, updates[i].index);

		if (updates[i].is_table) {
			if (updates[i].len < 8u)
				return omci_resp_result(req, OMCI_RESULT_PARAMETER_ERROR, resp);
			if (all_ff(updates[i].data + 8u, updates[i].len - 8u)) {
				table_remove(attr, updates[i].data, 8u);
			} else if (table_upsert(attr, updates[i].data, 8u,
						updates[i].data, updates[i].len) != 0) {
				return omci_resp_result(req, OMCI_RESULT_PARAMETER_ERROR, resp);
			}
		} else {
			memcpy(attr->value, updates[i].data, updates[i].len);
		}
	}
	increment_mib_sync(mib);
	return omci_resp_result(req, OMCI_RESULT_SUCCESS, resp);
}

static int handle_set_table(omci_mib_t *mib, const omci_request_t *req,
			    omci_response_t *resp)
{
	omci_entity_t *ent = mib_find(mib, req->class_id, req->entity_id);
	uint16_t mask = req->attribute_mask;
	uint8_t idx = 1u;
	omci_attr_t *attr;
	size_t off;

	if (!ent)
		return entity_error(mib, req, resp);
	if (mask == 0u || (mask & (uint16_t)(mask - 1u)) != 0u)
		return omci_resp_result(req, OMCI_RESULT_PARAMETER_ERROR, resp);
	while ((mask & 0x8000u) == 0u) {
		mask <<= 1;
		idx++;
	}

	attr = entity_attr(ent, idx);
	if (!attr)
		return omci_resp_result(req, OMCI_RESULT_ATTRIBUTE_FAILED, resp);
	if (!attr->is_table || !attr->writable || attr->len < 8u ||
	    req->content_len == 0u || (req->content_len % attr->len) != 0u) {
		return omci_resp_result(req, OMCI_RESULT_PARAMETER_ERROR, resp);
	}

	for (off = 0u; off < req->content_len; off += attr->len) {
		const uint8_t *row = req->content + off;

		if (all_ff(row + 8u, attr->len - 8u)) {
			table_remove(attr, row, 8u);
		} else if (table_upsert(attr, row, 8u, row, attr->len) != 0) {
			return omci_resp_result(req, OMCI_RESULT_PARAMETER_ERROR, resp);
		}
	}
	increment_mib_sync(mib);
	return omci_resp_result(req, OMCI_RESULT_SUCCESS, resp);
}

static int push_upload_record(omci_mib_t *mib, uint16_t class_id, uint16_t entity_id,
			      uint16_t mask, const uint8_t *values, size_t values_len)
{
	omci_upload_record_t *rec;

	if (mib->upload_count >= OMCI_MAX_UPLOAD_RECORDS)
		return -ENOSPC;
	if (mib->upload_count == mib->upload_cap) {
		size_t new_cap = (mib->upload_cap == 0u) ? 256u : mib->upload_cap * 2u;
		omci_upload_record_t *grown;

		if (new_cap > OMCI_MAX_UPLOAD_RECORDS)
			new_cap = OMCI_MAX_UPLOAD_RECORDS;
		grown = realloc(mib->upload_records, new_cap * sizeof(*grown));
		if (!grown)
			return -ENOMEM;
		mib->upload_records = grown;
		mib->upload_cap = new_cap;
	}
	rec = &mib->upload_records[mib->upload_count++];
	rec->class_id = class_id;
	rec->entity_id = entity_id;
	rec->attribute_mask = mask;
	rec->values_len = values_len;
	if (values_len > 0u)
		memcpy(rec->values, values, values_len);
	return 0;
}

static int handle_mib_upload(omci_mib_t *mib, const omci_request_t *req,
			     omci_response_t *resp)
{
	size_t i;

	if (req->class_id != OMCI_CLASS_ONU_DATA || req->entity_id != 0u)
		return entity_error(mib, req, resp);

	mib->upload_count = 0u;
	for (i = 0u; i < mib->entity_count; i++) {
		const omci_entity_t *ent = &mib->entities[i];
		uint16_t mask = 0u;
		uint8_t values[OMCI_BASELINE_UPLOAD_CAPACITY];
		size_t vlen = 0u;
		uint8_t idx;

		/* CTC requires LOID authentication attributes to be read with GET, not MIB Upload. */
		if (ent->class_id == OMCI_CLASS_CTC_LOID_AUTH)
			continue;

		for (idx = 1u; idx <= 16u; idx++) {
			const omci_attr_t *attr = entity_attr_const(ent, idx);

			if (!attr || !attr->upload || attr->is_table)
				continue;
			if (vlen > 0u && vlen + attr->len > OMCI_BASELINE_UPLOAD_CAPACITY) {
				if (push_upload_record(mib, ent->class_id, ent->entity_id,
						       mask, values, vlen) != 0)
					break;
				mask = 0u;
				vlen = 0u;
			}
			if (attr->len <= OMCI_BASELINE_UPLOAD_CAPACITY) {
				mask |= omci_attribute_bit(idx);
				memcpy(&values[vlen], attr->value, attr->len);
				vlen += attr->len;
			}
		}
		if (mask != 0u) {
			(void)push_upload_record(mib, ent->class_id, ent->entity_id,
						 mask, values, vlen);
		}
	}
	return omci_resp_mib_upload(req, (uint16_t)mib->upload_count, resp);
}

static int handle_mib_upload_next(const omci_mib_t *mib, const omci_request_t *req,
				  omci_response_t *resp)
{
	size_t seq = req->attribute_mask;

	if (req->class_id != OMCI_CLASS_ONU_DATA || req->entity_id != 0u)
		return entity_error(mib, req, resp);
	if (seq >= mib->upload_count)
		return omci_resp_mib_upload_next(req, 0u, 0u, 0u, NULL, 0u, resp);

	{
		const omci_upload_record_t *rec = &mib->upload_records[seq];

		return omci_resp_mib_upload_next(req, rec->class_id, rec->entity_id,
						 rec->attribute_mask, rec->values,
						 rec->values_len, resp);
	}
}

static int handle_mib_reset(omci_mib_t *mib, const omci_request_t *req,
			    omci_response_t *resp)
{
	omci_entity_t saved_loid;
	bool had_loid = false;
	const omci_entity_t *loid;

	if (req->class_id != OMCI_CLASS_ONU_DATA || req->entity_id != 0u)
		return entity_error(mib, req, resp);

	/* The CTC LOID Authentication ME survives MIB Reset with every attribute unchanged. */
	loid = omci_mib_find_const(mib, OMCI_CLASS_CTC_LOID_AUTH, 0u);
	if (loid) {
		saved_loid = *loid; /* scalar-only entity; no heap pointers */
		had_loid = true;
	}

	mib_clear_entities(mib);
	free(mib->table_snapshot.bytes);
	mib->table_snapshot.bytes = NULL;
	mib->table_snapshot.valid = false;
	mib->table_snapshot.len = 0u;
	mib->upload_count = 0u;
	mib->has_pending_msk = false;
	mib->avc_count = 0u;

	if (mib_populate_autonomous(mib) != 0)
		return omci_resp_result(req, OMCI_RESULT_PARAMETER_ERROR, resp);
	if (had_loid)
		(void)mib_insert_move(mib, OMCI_CLASS_CTC_LOID_AUTH, 0u, false, &saved_loid);

	return omci_resp_result(req, OMCI_RESULT_SUCCESS, resp);
}

int omci_mib_dispatch(omci_mib_t *mib, const omci_request_t *req, omci_response_t *resp)
{
	const omci_me_def_t *def;

	if (!mib || !req || !resp)
		return -EINVAL;
	if (req->class_id == OMCI_CLASS_ENHANCED_SECURITY_CONTROL && !mib->enhanced_security)
		return omci_resp_result(req, OMCI_RESULT_UNKNOWN_ME, resp);
	def = omci_schema_find(req->class_id);
	if (!def)
		return omci_resp_result(req, OMCI_RESULT_UNKNOWN_ME, resp);
	if (!omci_schema_supports_action(def, req->action))
		return omci_resp_result(req, OMCI_RESULT_COMMAND_NOT_SUPPORTED, resp);

	switch (req->action) {
	case OMCI_ACTION_CREATE:
		return handle_create(mib, req, resp);
	case OMCI_ACTION_DELETE:
		return handle_delete(mib, req, resp);
	case OMCI_ACTION_GET:
	case OMCI_ACTION_GET_CURRENT_DATA:
		return handle_get(mib, req, resp);
	case OMCI_ACTION_GET_ALL_ALARMS:
		return omci_resp_get_all_alarms(req, 0u, resp);
	case OMCI_ACTION_GET_ALL_ALARMS_NEXT:
		return omci_resp_get_all_alarms_next_empty(req, resp);
	case OMCI_ACTION_GET_NEXT:
		return handle_get_next(mib, req, resp);
	case OMCI_ACTION_SET:
		return handle_set(mib, req, resp);
	case OMCI_ACTION_SET_TABLE:
		return handle_set_table(mib, req, resp);
	case OMCI_ACTION_MIB_UPLOAD:
		return handle_mib_upload(mib, req, resp);
	case OMCI_ACTION_MIB_UPLOAD_NEXT:
		return handle_mib_upload_next(mib, req, resp);
	case OMCI_ACTION_MIB_RESET:
		return handle_mib_reset(mib, req, resp);
	case OMCI_ACTION_SYNCHRONIZE_TIME:
		if (req->class_id != OMCI_CLASS_ONU_G || req->entity_id != 0u)
			return entity_error(mib, req, resp);
		return omci_resp_sync_time_success(req, resp);
	default:
		return omci_resp_result(req, OMCI_RESULT_COMMAND_NOT_SUPPORTED, resp);
	}
}
